# Charlec CM-832065 · Medidor de capacitancia

Medidor de capacitancia de banco para laboratorios de electrónica, **de pF a mF** en cuatro rangos. Mide cuánto tarda el capacitor en cargarse a través de una resistencia conocida; el comparador que avisa cuando llega al umbral es el **op-amp discreto de ocho transistores** que el equipo construyó en la primera parte del curso ([OpAmp](https://github.com/santiagoparejaorozco/OpAmp)).

Universidad del Norte - Electrónica III - Prof. Mauricio Pardo - 2026-30
Charlec (Grupo Charlie): Santiago Pareja Orozco, Samuel Ortiz y Henry Blanco

![CM-832065 terminado](fotos/foto_perspectiva.jpg)

## Cómo mide

1. **Descarga** el capacitor a 0 V por la rama del rango elegido.
2. **Carga** desde 5 V por una resistencia conocida y arranca el cronómetro.
3. **Compara**: el op-amp, en lazo abierto, salta cuando el capacitor llega al umbral del divisor 3,3 kΩ / 5,6 kΩ (≈ 3,16 V, cerca del 63 % de 5 V). Su salida entra a D8.
4. **Calcula** C = t / (R · ln(5 / (5 − Vumbral))).

En el rango de pF el tiempo se mide con la captura del Timer1 (62,5 ns por cuenta); en los demás, con `micros()`.

## El equipo

| | |
|---|---|
| Rango | De pF a mF, en cuatro rangos |
| Microcontrolador | Arduino Nano (ATmega328P, 16 MHz) sobre la PCB |
| Comparador | Op-amp discreto propio (2N3904 / 2N3906, C1 = 100 pF) |
| Pantalla | LCD 16×2 con módulo I²C |
| Modos | Continuo y discreto (palanca CONTINUO / DISCRETO; en discreto se mide con el botón MEDIR) |
| Conexión del capacitor | Mini protoboard en el panel, marcas + y − |
| Alimentación | 5 V por el USB-C de la trasera (POWER), interruptor ON/OFF |
| Caja | Acrílico, 20 × 20 cm, tapa blanca y laterales grises |

## Contenido

| Carpeta | Qué hay |
|---|---|
| [`firmware/medidor_capacitancia`](firmware/medidor_capacitancia) | Código del Arduino (`medidor_capacitancia.ino`) |
| [`simulacion`](simulacion) | `Medidor_Comparador_OpAmp_v2.asc`: el op-amp como comparador en los cuatro rangos, en LTspice (simulación del prototipado) |
| [`pcb/eagle`](pcb/eagle) | Esquemático y PCB del medidor (Eagle / Fusion Electronics) |
| [`pcb/gerber`](pcb/gerber) | Gerber de la PCB |
| [`docs`](docs) | Bitácora del proyecto, manual de usuario (tríptico) y tabla de mediciones |
| [`fotos`](fotos) | Fotos del equipo terminado e imágenes del modelo 3D |
| [`modelo-3d`](modelo-3d) | Modelo 3D interactivo (abre `index.html` en el navegador) |

## Firmware

Abre `firmware/medidor_capacitancia/medidor_capacitancia.ino` en el Arduino IDE. Necesita la librería **LiquidCrystal I2C** (Frank de Brabander); `Wire` y `EEPROM` vienen con el IDE. Placa: *Arduino Nano*, procesador *ATmega328P*. La LCD se busca en la dirección I²C 0x27.

**Pines**

| Pin | Uso |
|---|---|
| D8 | Salida del comparador (captura del Timer1, ICP1) |
| D11 | Rama de carga de 100 kΩ (rangos pF y nF) |
| D10 | Rama de carga de 1 kΩ (rango µF) |
| D9 | Rama de carga de 330 Ω (rango mF) |
| D7 / D6 / D5 / D4 | Selección de rango pF / nF / µF / mF (activo en alto, pull-down de 1 kΩ) |
| D2 | Modo: bajo = continuo, alto = discreto |
| D3 | Botón MEDIR (`INPUT_PULLUP`) |
| A4 / A5 | LCD I²C (SDA / SCL) |

**Modos**

- **Continuo:** mide y actualiza la pantalla sin parar.
- **Discreto:** cada vez que se oprime MEDIR, mide durante 30 s, muestra el avance en % y deja el promedio en pantalla.

**Calibración por el monitor serie** (9600 baudios), guardada en la EEPROM:

| Comando | Qué hace |
|---|---|
| `z` | Cero del rango pF (sin capacitor) |
| `k` | Escala del rango pF (con un capacitor de 100 pF) |
| `n` | Cero del rango nF (sin capacitor) |
| `h` | Ayuda |

## Resultados

Se midieron 20 capacitores con el CM-832065 y con un multímetro Fluke ([tabla](docs/tabla_mediciones_capacitores.xlsx)). Criterio: |error| ≤ 20 %. El Fluke no mide pF, así que en ese rango se compara con el valor nominal.

| Dato | Valor |
|---|---|
| Dentro de ±20 % | 19 de 20 |
| Cumplen contra el Fluke | 11 de 12 |
| Error medio absoluto contra el Fluke | 7,7 % |
| Peor caso en µF y mF (contra el Fluke) | 8,0 % |

El único fuera fue el cerámico de 10 nF (−39,3 % contra el Fluke, +15,3 % contra su nominal).

## Más

- Página web del proyecto: https://opampeleciii.netlify.app/medidor

## Licencia

MIT. Ver [LICENSE](LICENSE).
