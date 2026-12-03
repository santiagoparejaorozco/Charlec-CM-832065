/*
  Medidor de capacitancia profesional - Arduino Nano (ATmega328P)
  4 rangos: pF, nF, uF, mF  |  LCD I2C 16x2  |  Serial 9600

  SELECTORES DE RANGO (jumper a 5 V = activo, pull-down externo 1k a GND):
    D7 = pF   (rama D11, 100k, captura Timer1 en D8/ICP1)
    D6 = nF   (rama D11, 100k, micros())
    D5 = uF   (rama D10, 1k)
    D4 = mF   (rama D9, 330)
  Comparador / salida del op-amp -> D8
  D12 (10M) sin usar, en alta impedancia
  LCD I2C -> A4 SDA, A5 SCL

  MODO DE OPERACION (D2, 5 V = alto, con pull-down externo a GND):
    D2 en BAJO = CONTINUO (mide y actualiza sin parar)
    D2 en ALTO = DISCRETO (cada cambio de D3, alto->bajo o bajo->alto,
                 mide durante 30 s, muestra progreso % y deja el promedio)
    D3 (boton de medir) usa INPUT_PULLUP.

  COMANDOS SERIAL: z = cero pF (sin capacitor) | k = escala pF (con 100 pF)
                   n = cero nF (sin capacitor)  | h = ayuda
*/

#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <EEPROM.h>
#include <avr/pgmspace.h>

// ---------------- Pines ----------------
const byte PIN_COMPARADOR = 8;
const byte PIN_MODO = 2;
const byte PIN_DISPARO = 3;

// ---------------- Parametros del circuito ----------------
const float VCC = 5.0;
const float V_UMBRAL = 3.16;
const byte SELECTOR_ACTIVO = HIGH;

const byte U_PF = 0;
const byte U_NF = 1;
const byte U_UF = 2;
const byte U_MF = 3;

// Modo discreto
const unsigned long DURACION_DISCRETO_MS = 30000UL;
const byte MAX_FALLOS_PF = 5;

// ---------------- Rango pF (Timer1) ----------------
const float R_PF_OHM = 100000.0;
const float CAL_PF = 100.0;
const byte N_PF = 32;
const float NS_POR_TICK = 62.5;

// ---------------- EEPROM ----------------
const int EE_ESCALA_MAGIC = 0;   // uint16
const int EE_ESCALA = 2;         // float
const int EE_BASE_MAGIC = 6;     // uint16
const int EE_BASE = 8;           // float
const int EE_NF_MAGIC = 12;      // uint16
const int EE_NF = 14;            // float
const uint16_t MAGIC_ESCALA = 0xCA11;
const uint16_t MAGIC_BASE = 0xBA5E;
const uint16_t MAGIC_NF = 0x0FF5;

float baseTicks = 91.0;          // cero pF por defecto (comando z)
float pfPorTick = 0.625;         // escala pF por defecto (comando k)
float offsetNF_nF = 0.2;         // parasita nF por defecto (comando n)
float dispersion = 0;

// ---------------- Tabla de rangos ----------------
struct Rango {
  const char *nombre;
  byte pinRama;
  byte pinSelector;
  float R;
  unsigned long descargaMinMs;
  byte unidad;
};

const byte NUM_RANGOS = 4;

const Rango RANGOS[NUM_RANGOS] = {
  { "pF", 11, 7, 100000.0, 1000, U_PF },
  { "nF", 11, 6, 100000.0, 1000, U_NF },
  { "uF", 10, 5, 1000.0,    500, U_UF },
  { "mF",  9, 4, 330.0,     300, U_MF }
};

const int SEL_NINGUNO = -1;
const int SEL_VARIOS = -2;

LiquidCrystal_I2C lcd(0x27, 16, 2);

float factorLn;
float factorBajada;

const unsigned long TIEMPO_MAXIMO_US = 5000000UL;
const unsigned long DESCARGA_MAX_MS = 15000;
const unsigned long ESPERA_UMBRAL_MAX_MS = 30000;
const unsigned long MOSTRAR_RESULTADO_MS = 1000;

float ultimaC_uF = 0.0;
bool descargaCompleta = false;

// ---------------- Estado de la interfaz ----------------
bool ultimoD3 = true;
bool hayResultado = false;
char resL0[17];
char resL1[17];

// Progreso del modo discreto
bool progActivo = false;
bool abortar = false;
unsigned long progT0 = 0;
unsigned long ultimoLcdMs = 0;
unsigned int progN = 0;
byte ultimoPct = 255;
int progSel = SEL_NINGUNO;
byte cambiosSeguidos = 0;
char progNombre[4];

// ---------------- LCD ----------------
void lcdLinea(byte fila, const char *texto) {
  char buf[17];
  snprintf(buf, sizeof(buf), "%-16s", texto);
  lcd.setCursor(0, fila);
  lcd.print(buf);
}

void lcdLinea(byte fila, const __FlashStringHelper *texto) {
  char tmp[17];
  strncpy_P(tmp, (PGM_P)texto, 16);
  tmp[16] = 0;
  lcdLinea(fila, (const char *)tmp);
}

// Linea 0 con la marca de modo en la ultima columna (C = continuo, D = discreto)
void lcdLineaModo(const char *texto, char marca) {
  char buf[17];
  snprintf(buf, sizeof(buf), "%-15s%c", texto, marca);
  lcd.setCursor(0, 0);
  lcd.print(buf);
}

void nombreLCD(const Rango &r, char *out) {
  if (r.unidad == U_UF) {
    out[0] = '\xE4';
    out[1] = 'F';
    out[2] = 0;
  } else {
    strcpy(out, r.nombre);
  }
}

// ---------------- Ramas ----------------
void ramasEnAltaImpedancia() {
  for (byte i = 0; i < NUM_RANGOS; i++) {
    digitalWrite(RANGOS[i].pinRama, LOW);
    pinMode(RANGOS[i].pinRama, INPUT);
  }
  digitalWrite(12, LOW);
  pinMode(12, INPUT);
}

// ---------------- Entradas ----------------
int leerSeleccion() {
  int seleccionado = SEL_NINGUNO;
  byte activos = 0;

  for (byte i = 0; i < NUM_RANGOS; i++) {
    if (digitalRead(RANGOS[i].pinSelector) == SELECTOR_ACTIVO) {
      activos++;
      seleccionado = i;
    }
  }

  if (activos == 0) return SEL_NINGUNO;
  if (activos > 1) return SEL_VARIOS;
  return seleccionado;
}

int leerSeleccionEstable() {
  static int previa = SEL_NINGUNO;
  int a = leerSeleccion();
  delay(10);
  int b = leerSeleccion();
  if (a == b) previa = a;
  return previa;
}

// D2 en BAJO = continuo, D2 en ALTO = discreto
bool leerModoContinuo() {
  static bool previo = true;
  bool a = (digitalRead(PIN_MODO) == LOW);
  delay(5);
  bool b = (digitalRead(PIN_MODO) == LOW);
  if (a == b) previo = a;
  return previo;
}

bool detectarDisparo() {
  bool v = digitalRead(PIN_DISPARO);
  if (v == ultimoD3) return false;
  delay(30);
  bool v2 = digitalRead(PIN_DISPARO);
  if (v2 != v) return false;
  ultimoD3 = v2;
  return true;
}

void listaSeleccionados(char *buf, byte tam, bool paraLCD) {
  buf[0] = 0;
  byte pos = 0;
  for (int i = NUM_RANGOS - 1; i >= 0; i--) {
    if (digitalRead(RANGOS[i].pinSelector) == SELECTOR_ACTIVO) {
      char n[4];
      if (paraLCD) nombreLCD(RANGOS[i], n);
      else strcpy(n, RANGOS[i].nombre);
      byte len = strlen(n);
      if (pos + len + 2 < tam) {
        if (pos) buf[pos++] = ' ';
        strcpy(buf + pos, n);
        pos += len;
      }
    }
  }
}

// ---------------- Progreso (modo discreto) ----------------
void actualizarProgreso() {
  if (!progActivo) return;

  if (digitalRead(PIN_MODO) == LOW || leerSeleccion() != progSel) {
    if (++cambiosSeguidos >= 3) abortar = true;
  } else {
    cambiosSeguidos = 0;
  }

  unsigned long el = millis() - progT0;
  if (el > DURACION_DISCRETO_MS) el = DURACION_DISCRETO_MS;
  byte pct = (byte)(el / (DURACION_DISCRETO_MS / 100));

  if (pct != ultimoPct || millis() - ultimoLcdMs >= 500) {
    char l[17];
    snprintf(l, sizeof(l), "Midiendo... %3u%%", (unsigned int)pct);
    lcdLinea(0, l);
    snprintf(l, sizeof(l), "%s n=%u", progNombre, progN);
    lcdLinea(1, l);
    ultimoPct = pct;
    ultimoLcdMs = millis();
  }
}

// ---------------- Descarga ----------------
unsigned long cincoTau(float tauMs, unsigned long minimoMs) {
  float t = 5.0 * tauMs;

  if (t < minimoMs) return minimoMs;
  if (t > DESCARGA_MAX_MS) return DESCARGA_MAX_MS;

  return (unsigned long)t;
}

void esperarDescarga(unsigned long ms, const char *nombreRango, bool conProgreso) {
  if (conProgreso) {
    unsigned long t0 = millis();
    while (millis() - t0 < ms && !abortar) {
      actualizarProgreso();
      delay(20);
    }
    return;
  }

  if (ms < 1500) {
    delay(ms);
    return;
  }

  char linea[17];
  unsigned long t0 = millis();
  long ultimoSeg = -1;

  while (millis() - t0 < ms) {
    long seg = (long)((ms - (millis() - t0)) / 1000) + 1;

    if (seg != ultimoSeg) {
      snprintf(linea, sizeof(linea), "Descargando %s", nombreRango);
      lcdLinea(0, linea);

      snprintf(linea, sizeof(linea), "Faltan %ld s", seg);
      lcdLinea(1, linea);

      ultimoSeg = seg;
    }
  }
}

// Devuelve false si el comparador nunca baja (problema de circuito)
bool descargarCapacitor(const Rango &r, bool conProgreso) {
  digitalWrite(r.pinRama, LOW);
  pinMode(r.pinRama, OUTPUT);

  unsigned long t0 = millis();
  bool avisado = false;
  unsigned long tBajadaMs = 0;

  while (digitalRead(PIN_COMPARADOR) == HIGH) {
    unsigned long transcurrido = millis() - t0;

    if (transcurrido >= ESPERA_UMBRAL_MAX_MS) {
      return false;
    }

    if (conProgreso) {
      actualizarProgreso();
      if (abortar) return true;
    } else if (!avisado && transcurrido > 300) {
      char linea[17];
      snprintf(linea, sizeof(linea), "Descargando %s", r.nombre);
      lcdLinea(0, linea);
      lcdLinea(1, F("Esperando umbral"));
      avisado = true;
    }
  }

  tBajadaMs = millis() - t0;

  unsigned long extraMs;

  if (descargaCompleta && tBajadaMs == 0) {
    extraMs = r.descargaMinMs;
  } else {
    float tauMs = r.R * ultimaC_uF / 1000.0;
    float tauMinMs = tBajadaMs / factorBajada;

    if (tauMinMs > tauMs) tauMs = tauMinMs;

    extraMs = cincoTau(tauMs, r.descargaMinMs);
  }

  esperarDescarga(extraMs, r.nombre, conProgreso);

  return true;
}

// ---------------- Medicion con micros() (nF, uF, mF) ----------------
bool medirUnaVez(const Rango &r, unsigned long &tiempoCarga) {
  digitalWrite(r.pinRama, LOW);
  pinMode(r.pinRama, OUTPUT);

  delay(5);

  unsigned long inicio = micros();
  digitalWrite(r.pinRama, HIGH);

  while (digitalRead(PIN_COMPARADOR) == LOW) {
    if ((unsigned long)(micros() - inicio) >= TIEMPO_MAXIMO_US) {
      digitalWrite(r.pinRama, LOW);
      return false;
    }
  }

  tiempoCarga = micros() - inicio;

  digitalWrite(r.pinRama, LOW);

  return true;
}

// ---------------- Medicion pF con Timer1 (captura en D8 = ICP1) ----------------
// D11 = PB3 (rama 100k), D8 = PB0 (comparador)
bool medirTicks(uint16_t &ticks) {
  PORTB &= ~(1 << PB3);
  DDRB |= (1 << PB3);

  unsigned long t0 = micros();
  while (PINB & (1 << PB0)) {
    if (micros() - t0 > 20000UL) return false;
  }
  delayMicroseconds(800);

  noInterrupts();
  TCCR1A = 0;
  TCCR1B = (1 << ICES1) | (1 << CS10);
  TIFR1 = (1 << ICF1) | (1 << TOV1);
  TCNT1 = 0;
  PORTB |= (1 << PB3);

  while (!(TIFR1 & (1 << ICF1))) {
    if (TIFR1 & (1 << TOV1)) break;
  }

  bool ok = TIFR1 & (1 << ICF1);
  ticks = ICR1;
  PORTB &= ~(1 << PB3);
  interrupts();
  TCCR1B = 0;
  return ok;
}

bool medirPromedio(float &prom) {
  uint16_t a[N_PF];
  byte n = 0;

  for (byte i = 0; i < N_PF; i++) {
    uint16_t t;
    if (medirTicks(t)) a[n++] = t;
  }
  if (n < N_PF / 2) return false;

  for (byte i = 1; i < n; i++) {
    uint16_t v = a[i];
    int j = i - 1;
    while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; j--; }
    a[j + 1] = v;
  }

  byte ini = n / 4, fin = n - n / 4;
  float suma = 0;
  for (byte i = ini; i < fin; i++) suma += a[i];
  prom = suma / (fin - ini);
  dispersion = a[fin - 1] - a[ini];
  return true;
}

// Una muestra de cualquier rango. c_uF sin correccion de parasita nF.
bool tomarMuestra(const Rango &r, float &c_uF, unsigned long &tCarga_us) {
  if (r.unidad == U_PF) {
    float prom;
    if (!medirPromedio(prom)) return false;
    c_uF = (prom - baseTicks) * pfPorTick / 1000000.0;
    tCarga_us = (unsigned long)(prom * NS_POR_TICK / 1000.0);
    return true;
  }

  unsigned long t;
  if (!medirUnaVez(r, t)) return false;
  tCarga_us = t;
  c_uF = t / (r.R * factorLn);
  return true;
}

// ---------------- Formato ----------------
void formatearCapacitancia(float c_uF, byte unidadRango, char *salida, byte tam, bool paraLCD) {
  float valor;
  const char *unidad;

  switch (unidadRango) {
    case U_PF:
      valor = c_uF * 1000000.0;
      unidad = "pF";
      break;

    case U_NF:
      valor = c_uF * 1000.0;
      unidad = "nF";
      break;

    case U_MF:
      valor = c_uF / 1000.0;
      unidad = "mF";
      break;

    default:
      valor = c_uF;
      unidad = paraLCD ? "\xE4" "F" : "uF";
      break;
  }

  byte decimales;

  if (valor < 1.0) decimales = 4;
  else if (valor < 10.0) decimales = 3;
  else if (valor < 100.0) decimales = 2;
  else if (valor < 1000.0) decimales = 1;
  else decimales = 0;

  char num[14];
  dtostrf(valor, 1, decimales, num);
  snprintf(salida, tam, "C=%s %s", num, unidad);
}

// ---------------- Calibraciones ----------------
void calibrarCero() {
  lcdLinea(0, F("Sin capacitor!"));
  lcdLinea(1, F("Cero pF en 4 s"));
  Serial.println(F("Calibrando CERO pF: no conectes capacitor..."));
  delay(4000);

  float p;
  if (medirPromedio(p)) {
    baseTicks = p;
    EEPROM.put(EE_BASE_MAGIC, MAGIC_BASE);
    EEPROM.put(EE_BASE, baseTicks);

    Serial.print(F("Base: "));
    Serial.print(baseTicks, 1);
    Serial.print(F(" ticks = "));
    Serial.print(baseTicks * NS_POR_TICK / 1000.0, 3);
    Serial.println(F(" us (guardada)"));

    lcdLinea(0, F("Cero pF guardado"));
    lcdLinea(1, F(""));
  } else {
    Serial.println(F("ERROR: no se pudo calibrar el cero (revisa D11/D8)"));
    lcdLinea(0, F("Error cero pF"));
    lcdLinea(1, F("Revise D11/D8"));
  }
  delay(1500);
}

void calibrarEscala() {
  lcdLinea(0, F("Cal 100 pF"));
  lcdLinea(1, F("Midiendo..."));
  Serial.println(F("Calibrando ESCALA pF con capacitor de referencia..."));

  float p;
  if (!medirPromedio(p)) {
    Serial.println(F("ERROR: sin medicion valida"));
    return;
  }

  float delta = p - baseTicks;
  Serial.print(F("Delta medido: "));
  Serial.print(delta, 1);
  Serial.println(F(" ticks"));

  if (delta < 20.0) {
    Serial.println(F("ERROR: delta muy bajo. Esta conectado el capacitor de 100 pF?"));
    lcdLinea(0, F("No veo capacitor"));
    lcdLinea(1, F("Cal. cancelada"));
    delay(2000);
    return;
  }

  float nuevo = CAL_PF / delta;
  float teorico = NS_POR_TICK * 1e-9 / (R_PF_OHM * factorLn) * 1e12;
  float razon = nuevo / teorico;

  Serial.print(F("Escala nueva: "));
  Serial.print(nuevo, 4);
  Serial.print(F(" pF/tick (teorica "));
  Serial.print(teorico, 4);
  Serial.print(F(", razon "));
  Serial.print(razon, 3);
  Serial.println(F(")"));

  if (razon < 0.5 || razon > 2.0) {
    Serial.println(F("AVISO: la escala se aleja mucho de la teorica. No se guarda."));
    lcdLinea(0, F("Escala rara"));
    lcdLinea(1, F("No se guardo"));
    delay(2000);
    return;
  }

  pfPorTick = nuevo;
  EEPROM.put(EE_ESCALA_MAGIC, MAGIC_ESCALA);
  EEPROM.put(EE_ESCALA, pfPorTick);
  Serial.println(F("Escala guardada en EEPROM."));
  lcdLinea(0, F("Escala guardada"));
  lcdLinea(1, F(""));
  delay(1500);
}

void calibrarCeroNF() {
  const Rango &r = RANGOS[1];

  lcdLinea(0, F("nF sin capacitor"));
  lcdLinea(1, F("Cero nF en 4 s"));
  Serial.println(F("Calibrando CERO nF: sin capacitor en el rango nF..."));
  delay(4000);

  if (!descargarCapacitor(r, false)) {
    Serial.println(F("ERROR: el comparador no baja (revisa D11/D8)"));
    lcdLinea(0, F("Error cero nF"));
    lcdLinea(1, F("Revise D11/D8"));
    ramasEnAltaImpedancia();
    delay(1500);
    return;
  }

  float suma = 0;
  byte n = 0;

  for (byte i = 0; i < 8; i++) {
    unsigned long t;
    if (!medirUnaVez(r, t)) break;
    suma += t / (r.R * factorLn);
    n++;
    float tauMs = (t / factorLn) / 1000.0;
    esperarDescarga(cincoTau(tauMs, r.descargaMinMs), r.nombre, false);
  }

  ramasEnAltaImpedancia();

  if (n == 0) {
    Serial.println(F("ERROR: sin medicion valida en nF"));
    lcdLinea(0, F("Error cero nF"));
    lcdLinea(1, F("Sin medicion"));
    delay(1500);
    return;
  }

  offsetNF_nF = suma / n * 1000.0;
  EEPROM.put(EE_NF_MAGIC, MAGIC_NF);
  EEPROM.put(EE_NF, offsetNF_nF);

  Serial.print(F("Parasita nF: "));
  Serial.print(offsetNF_nF, 3);
  Serial.println(F(" nF (guardada)"));

  lcdLinea(0, F("Cero nF guardado"));
  lcdLinea(1, F(""));
  delay(1500);
}

void imprimirAyuda() {
  Serial.println(F("Comandos: z = cero pF (sin capacitor)"));
  Serial.println(F("          k = escala pF (con capacitor de 100 pF)"));
  Serial.println(F("          n = cero nF (sin capacitor)"));
  Serial.println(F("          h = esta ayuda"));
  Serial.println(F("D2 bajo = modo continuo, D2 alto = modo discreto (boton de medir)"));
}

void procesarSerial() {
  if (!Serial.available()) return;
  char c = Serial.read();
  if (c == 'z' || c == 'Z') calibrarCero();
  else if (c == 'k' || c == 'K') calibrarEscala();
  else if (c == 'n' || c == 'N') calibrarCeroNF();
  else if (c == 'h' || c == 'H') imprimirAyuda();
}

// ---------------- Mensajes de estado ----------------
void lineasModo(bool continuo) {
  if (continuo) {
    lcdLinea(0, F("Modo: CONTINUO"));
    lcdLinea(1, F("Medicion libre"));
  } else {
    lcdLinea(0, F("Modo: DISCRETO"));
    lcdLinea(1, F("Pulse el boton"));
  }
}

void mostrarSeleccione(bool continuo) {
  if ((millis() / 1500) % 2 == 0) {
    lcdLinea(0, F("Seleccione rango"));
    lcdLinea(1, F("de mF hasta pF"));
  } else {
    lineasModo(continuo);
  }
}

void mostrarVarios(bool continuo) {
  if ((millis() / 1500) % 2 == 0) {
    char lista[17];
    listaSeleccionados(lista, sizeof(lista), true);
    lcdLinea(0, F("Varios rangos:"));
    lcdLinea(1, lista);
  } else {
    lineasModo(continuo);
  }
}

void anunciarSeleccion(int sel, bool continuo) {
  if (sel == SEL_NINGUNO) {
    Serial.println(F("Seleccione un rango desde mF hasta pF (jumpers D4 a D7)."));
  } else if (sel == SEL_VARIOS) {
    char lista[17];
    listaSeleccionados(lista, sizeof(lista), false);
    Serial.print(F("Error: varios rangos seleccionados: "));
    Serial.print(lista);
    Serial.println(F(". Deje solo uno."));
  } else {
    Serial.print(F("Rango seleccionado: "));
    Serial.print(RANGOS[sel].nombre);
    Serial.print(F(" | Modo: "));
    Serial.println(continuo ? F("CONTINUO") : F("DISCRETO"));
  }
}

// ---------------- Modo continuo ----------------
void medirPF() {
  float prom;

  if (!medirPromedio(prom)) {
    Serial.println(F("pF: fuera de rango o sin umbral (si es grande, usa el rango nF)"));
    lcdLinea(0, F("pF fuera rango"));
    lcdLinea(1, F("Use rango nF"));
    descargaCompleta = false;
    delay(500);
    return;
  }

  float deltaTicks = prom - baseTicks;
  float cpf = deltaTicks * pfPorTick;

  Serial.print(F("Total: "));
  Serial.print(prom * NS_POR_TICK / 1000.0, 3);
  Serial.print(F(" us | Delta: "));
  Serial.print(deltaTicks, 1);
  Serial.print(F(" ticks | Disp: "));
  Serial.print(dispersion, 0);
  Serial.print(F(" | C = "));
  Serial.print(cpf, 1);
  Serial.println(F(" pF"));

  if (cpf < 0.0) cpf = 0.0;

  char l[17], num[10];
  dtostrf(prom * NS_POR_TICK / 1000.0, 1, 2, num);
  snprintf(l, sizeof(l), "pF t=%sus", num);
  lcdLineaModo(l, 'C');

  dtostrf(cpf, 1, 1, num);
  snprintf(l, sizeof(l), "C=%s pF", num);
  lcdLinea(1, l);

  ultimaC_uF = cpf / 1000000.0;
  descargaCompleta = false;

  delay(300);
}

void medirContinuoClasico(const Rango &r) {
  char nl[4];
  nombreLCD(r, nl);

  if (!descargarCapacitor(r, false)) {
    ramasEnAltaImpedancia();
    descargaCompleta = false;

    Serial.println(F("Error: el comparador sigue en HIGH despues de 30 s en LOW."));
    Serial.println(F("No es falta de tiempo: revise el camino de descarga y el comparador."));

    lcdLinea(0, F("Error: comp HIGH"));
    lcdLinea(1, F("No descarga 30s"));
    delay(2000);
    return;
  }

  Serial.print(F("Rango "));
  Serial.print(r.nombre);
  Serial.println(F(" - Iniciando carga..."));

  char linea[17];
  snprintf(linea, sizeof(linea), "Midiendo... %s", nl);
  lcdLineaModo(linea, 'C');
  lcdLinea(1, F(""));

  unsigned long tiempoCarga = 0;

  if (!medirUnaVez(r, tiempoCarga)) {
    Serial.println(F("Tiempo agotado: no se detecto el umbral."));
    Serial.println(F("-------------------------"));

    snprintf(linea, sizeof(linea), "T. agotado %s", nl);
    lcdLinea(0, linea);
    lcdLinea(1, F("C grande:R menor"));

    ultimaC_uF = TIEMPO_MAXIMO_US / (r.R * factorLn);
    descargaCompleta = false;

    delay(2000);
    ramasEnAltaImpedancia();
    return;
  }

  float capacitancia_uF = tiempoCarga / (r.R * factorLn);

  float capacitanciaCorregida_uF = capacitancia_uF;

  if (r.unidad == U_NF) {
    capacitanciaCorregida_uF -= offsetNF_nF / 1000.0;
  }

  if (capacitanciaCorregida_uF < 0.0) {
    capacitanciaCorregida_uF = 0.0;
  }

  char textoC[20];

  Serial.print(F("Tiempo hasta el umbral: "));
  Serial.print(tiempoCarga);
  Serial.println(F(" us"));

  Serial.print(F("Tiempo en milisegundos: "));
  Serial.print(tiempoCarga / 1000.0, 3);
  Serial.println(F(" ms"));

  Serial.print(F("Capacitancia bruta: "));
  Serial.print(capacitancia_uF, 6);
  Serial.println(F(" uF"));

  if (r.unidad == U_NF) {
    Serial.print(F("Parasita restada: "));
    Serial.print(offsetNF_nF, 3);
    Serial.println(F(" nF"));
  }

  Serial.print(F("Capacitancia corregida: "));
  Serial.print(capacitanciaCorregida_uF, 6);
  Serial.print(F(" uF ("));

  formatearCapacitancia(capacitanciaCorregida_uF, r.unidad, textoC, sizeof(textoC), false);
  Serial.print(textoC + 2);
  Serial.println(F(")"));

  Serial.println(F("-------------------------"));

  if (tiempoCarga < 10000UL) {
    snprintf(linea, sizeof(linea), "%s t=%luus", nl, tiempoCarga);
  } else {
    char num[12];
    dtostrf(tiempoCarga / 1000.0, 1, 2, num);
    snprintf(linea, sizeof(linea), "%s t=%sms", nl, num);
  }

  lcdLineaModo(linea, 'C');

  formatearCapacitancia(capacitanciaCorregida_uF, r.unidad, linea, sizeof(linea), true);
  lcdLinea(1, linea);

  float tauMs = (tiempoCarga / factorLn) / 1000.0;
  unsigned long descargaMs = cincoTau(tauMs, MOSTRAR_RESULTADO_MS);

  delay(descargaMs);

  ultimaC_uF = capacitancia_uF;
  descargaCompleta = (5.0 * tauMs <= DESCARGA_MAX_MS);

  ramasEnAltaImpedancia();
}

void medirContinuo(const Rango &r) {
  if (r.unidad == U_PF) medirPF();
  else medirContinuoClasico(r);
}

// ---------------- Modo discreto ----------------
void imprimirValor(float c_uF, byte unidad) {
  char t[20];
  formatearCapacitancia(c_uF, unidad, t, sizeof(t), false);
  Serial.println(t + 2);
}

void medirDiscreto(const Rango &r, int sel) {
  nombreLCD(r, progNombre);
  progSel = sel;
  progN = 0;
  progActivo = true;
  abortar = false;
  cambiosSeguidos = 0;
  ultimoPct = 255;
  ultimoLcdMs = 0;
  hayResultado = false;

  Serial.print(F("[DISCRETO] Inicio de medicion, rango "));
  Serial.println(r.nombre);

  progT0 = millis();
  actualizarProgreso();

  float suma = 0, cMin = 1e30, cMax = -1e30;
  byte fallos = 0;
  bool errorDescarga = false;
  unsigned long ultimoTc = 0;
  float ultimaMuestra = 0;

  if (r.unidad != U_PF) {
    if (!descargarCapacitor(r, true)) errorDescarga = true;
  }

  while (!errorDescarga && !abortar) {
    unsigned long cicloIni = millis();
    float c;
    unsigned long tc;

    if (tomarMuestra(r, c, tc)) {
      progN++;
      suma += c;
      if (c < cMin) cMin = c;
      if (c > cMax) cMax = c;
      ultimaMuestra = c;
      ultimoTc = tc;
      fallos = 0;

      if (r.unidad != U_PF) {
        float tauMs = (tc / factorLn) / 1000.0;
        esperarDescarga(cincoTau(tauMs, r.descargaMinMs), r.nombre, true);
      }
    } else {
      fallos++;
      if (r.unidad != U_PF || fallos >= MAX_FALLOS_PF) break;
    }

    actualizarProgreso();

    unsigned long ciclo = millis() - cicloIni;
    unsigned long el = millis() - progT0;
    if (el >= DURACION_DISCRETO_MS) break;
    if (DURACION_DISCRETO_MS - el < ciclo) break;
  }

  unsigned long duracion = millis() - progT0;
  progActivo = false;
  ramasEnAltaImpedancia();
  ultimoD3 = digitalRead(PIN_DISPARO);

  if (abortar) {
    Serial.println(F("[DISCRETO] Medicion cancelada (cambio de modo o rango)."));
    lcdLinea(0, F("Medicion"));
    lcdLinea(1, F("cancelada"));
    descargaCompleta = false;
    delay(1500);
    return;
  }

  if (errorDescarga) {
    Serial.println(F("Error: el comparador sigue en HIGH despues de 30 s en LOW."));
    lcdLinea(0, F("Error: comp HIGH"));
    lcdLinea(1, F("No descarga 30s"));
    descargaCompleta = false;
    delay(2000);
    return;
  }

  if (progN == 0) {
    descargaCompleta = false;
    if (r.unidad == U_PF) {
      Serial.println(F("pF: fuera de rango o sin umbral (si es grande, usa el rango nF)"));
      lcdLinea(0, F("pF fuera rango"));
      lcdLinea(1, F("Use rango nF"));
    } else {
      Serial.println(F("Tiempo agotado: no se detecto el umbral."));
      char l[17];
      snprintf(l, sizeof(l), "T. agotado %s", progNombre);
      lcdLinea(0, l);
      lcdLinea(1, F("C grande:R menor"));
      ultimaC_uF = TIEMPO_MAXIMO_US / (r.R * factorLn);
    }
    delay(2000);
    return;
  }

  float media = suma / progN;
  float minC = cMin;
  float maxC = cMax;

  if (r.unidad == U_NF) {
    float off = offsetNF_nF / 1000.0;
    media -= off;
    minC -= off;
    maxC -= off;
  }

  if (media < 0.0) media = 0.0;
  if (minC < 0.0) minC = 0.0;
  if (maxC < 0.0) maxC = 0.0;

  if (r.unidad == U_PF) {
    ultimaC_uF = media;
    descargaCompleta = false;
  } else {
    ultimaC_uF = ultimaMuestra;
    float tauMs = (ultimoTc / factorLn) / 1000.0;
    descargaCompleta = (5.0 * tauMs <= DESCARGA_MAX_MS);
  }

  Serial.println(F("--- Medicion discreta ---"));
  Serial.print(F("Rango: "));
  Serial.println(r.nombre);
  Serial.print(F("Muestras: "));
  Serial.println(progN);
  Serial.print(F("Duracion: "));
  Serial.print(duracion / 1000.0, 1);
  Serial.println(F(" s"));
  Serial.print(F("Promedio: "));
  imprimirValor(media, r.unidad);
  Serial.print(F("Minimo: "));
  imprimirValor(minC, r.unidad);
  Serial.print(F("Maximo: "));
  imprimirValor(maxC, r.unidad);
  Serial.println(F("-------------------------"));

  snprintf(resL0, sizeof(resL0), "Promedio n=%u", progN);
  formatearCapacitancia(media, r.unidad, resL1, sizeof(resL1), true);
  hayResultado = true;
}

void mostrarEsperaDiscreto(const Rango &r) {
  if (hayResultado) {
    lcdLineaModo(resL0, 'D');
    lcdLinea(1, resL1);
  } else {
    char n[4];
    char l[17];
    nombreLCD(r, n);
    lcdLinea(0, F("Pulsar boton"));
    snprintf(l, sizeof(l), "de medir (%s)", n);
    lcdLinea(1, l);
  }
}

// ---------------- Setup ----------------
void setup() {
  ramasEnAltaImpedancia();

  for (byte i = 0; i < NUM_RANGOS; i++) {
    pinMode(RANGOS[i].pinSelector, INPUT);
  }

  pinMode(PIN_COMPARADOR, INPUT);
  pinMode(PIN_MODO, INPUT);          // 5 V = discreto, pull-down externo = continuo
  pinMode(PIN_DISPARO, INPUT_PULLUP);
  ultimoD3 = digitalRead(PIN_DISPARO);

  Serial.begin(9600);

  lcd.init();
  lcd.backlight();

  factorLn = -log(1.0 - (V_UMBRAL / VCC));
  factorBajada = log(VCC / V_UMBRAL);

  pfPorTick = NS_POR_TICK * 1e-9 / (R_PF_OHM * factorLn) * 1e12;

  uint16_t magic;

  EEPROM.get(EE_ESCALA_MAGIC, magic);
  if (magic == MAGIC_ESCALA) {
    float g;
    EEPROM.get(EE_ESCALA, g);
    if (g > 0.2 && g < 2.0) pfPorTick = g;
  }

  EEPROM.get(EE_BASE_MAGIC, magic);
  if (magic == MAGIC_BASE) {
    float b;
    EEPROM.get(EE_BASE, b);
    if (b > 10.0 && b < 60000.0) baseTicks = b;
  }

  EEPROM.get(EE_NF_MAGIC, magic);
  if (magic == MAGIC_NF) {
    float o;
    EEPROM.get(EE_NF, o);
    if (o >= 0.0 && o < 50.0) offsetNF_nF = o;
  }

  Serial.println(F("Medidor de capacitores v1.0 - pF/nF/uF/mF"));
  Serial.print(F("pF: escala "));
  Serial.print(pfPorTick, 4);
  Serial.print(F(" pF/tick, base "));
  Serial.print(baseTicks, 1);
  Serial.println(F(" ticks"));
  Serial.print(F("nF: parasita "));
  Serial.print(offsetNF_nF, 3);
  Serial.println(F(" nF"));
  imprimirAyuda();

  lcdLinea(0, F("Medidor de Cap."));
  lcdLinea(1, F("Iniciando..."));

  delay(2000);
}

// ---------------- Loop ----------------
void loop() {
  static byte modoAnterior = 255;
  static int selAnterior = -100;

  procesarSerial();

  ramasEnAltaImpedancia();

  bool continuo = leerModoContinuo();
  bool disparo = detectarDisparo();

  if ((byte)continuo != modoAnterior) {
    modoAnterior = continuo;
    hayResultado = false;
    selAnterior = -100;
    ultimoD3 = digitalRead(PIN_DISPARO);
    disparo = false;

    lineasModo(continuo);
    Serial.print(F("Modo de medicion: "));
    Serial.println(continuo ? F("CONTINUO (D2 bajo)") : F("DISCRETO (D2 alto)"));
    delay(1200);
  }

  int sel = leerSeleccionEstable();

  if (sel != selAnterior) {
    selAnterior = sel;
    hayResultado = false;
    anunciarSeleccion(sel, continuo);
  }

  if (sel == SEL_NINGUNO) {
    if (disparo) Serial.println(F("Pulsacion ignorada: no hay rango seleccionado."));
    mostrarSeleccione(continuo);
    delay(200);
    return;
  }

  if (sel == SEL_VARIOS) {
    if (disparo) Serial.println(F("Pulsacion ignorada: hay varios rangos seleccionados."));
    mostrarVarios(continuo);
    delay(200);
    return;
  }

  const Rango &r = RANGOS[sel];

  if (continuo) {
    medirContinuo(r);
    return;
  }

  if (disparo) {
    medirDiscreto(r, sel);
  }

  mostrarEsperaDiscreto(r);
  delay(100);
}