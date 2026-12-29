# Arquitectura del Electribe 2 y de Freetribe

Todo lo que se sabe del hardware, de cómo lo usa el firmware de Korg y de cómo
lo usa el kernel de Freetribe.

**Nada de este documento se midió en el equipo.** Sale de leer manuales, de
desensamblar el firmware original y de leer nuestro código. Cada dato lleva su
origen:

| Marca | Origen | Confianza |
| --- | --- | --- |
| **[K]** | Firmware original de Korg (E2S `SYSTEM.VSB`), desensamblado o emulado | Alta: funciona en el equipo |
| **[D]** | Manual o hoja de datos del fabricante (`reference/`) | Alta |
| **[F]** | Código de Freetribe | Es lo que hace hoy el código, no prueba que sea correcto |
| **[I]** | Inferido a partir de los anteriores | Media, se explica el razonamiento |
| **[M]** | Medido en el equipo | Con el firmware de diagnóstico, corriendo en RAM |
| **[?]** | Sin confirmar | Hay que medirlo en el equipo |

Las direcciones `0xC00xxxxx` marcadas [K] son del firmware original cargado en
`0xC0000000`. En el archivo `SYSTEM.VSB` están en `dirección - 0xC0000000 + 0x100`.

## 1. Vista general

```
                      24 MHz                                24,576 MHz
                        |                                       |
  USB ---- USB0 --+-----+--------------+                +-------+--------+
  SD  -- MMCSD0 --+   AM1802           |                |  ADSP-BF523    |
                  |   ARM926EJ-S       |== EMIFA CS2 ==>| Host DMA (DMA1)|
  LCD ---- SPI0 --+   300 MHz          |    16 bits     |                |
  Flash -- SPI1 --+                    |--- SPI1 ------>| SPI esclavo    |-- SPORT0 -- códec
  Panel -- UART0 -+                    |<-- HWAIT ------|                |
  MIDI --- UART1 -+                    |<-- FRDY -------|                |
                  +---------+----------+                +-------+--------+
                            |                                   |
                       DDR2 64 MB                          SDRAM 32 MB
```

- La **CPU** maneja panel, pantalla, MIDI, USB, SD y flash.
- El **DSP** genera y procesa el audio. Arranca por SPI1 desde la CPU.
- Hay **dos caminos** entre los dos: SPI1 (arranque y mensajes) y un bus
  paralelo de 16 bits al Host DMA Port del DSP. Ver la sección 3.

## 2. CPU: AM1802

### 2.1 Relojes

| Reloj | Valor | Origen |
| --- | --- | --- |
| Oscilador principal | 24 MHz | [K] el PHY USB se configura con `REFFREQ = 2` (24 MHz) y el timer 1 cuenta 24.000.000 por segundo |
| CPU (`PLL0_SYSCLK1`) | 300 MHz | [F] 24 × 25 / 2 |
| `PLL0_SYSCLK2` | 150 MHz | [K] el divisor 300 de la UART MIDI da 31250 baudios exactos, y el timer 3 cuenta 150.000.000 por segundo |
| `PLL0_SYSCLK3` (EMIFA) | 100 MHz | [F] 24 × 25 / 2 / 3. Sin confirmar en el arranque de Korg [?] |
| DDR2 | 150 MHz | [F] `PLL1_SYSCLK1` = 300 MHz, dividido 2 |

SPI, UART, MMCSD, EDMA y USB cuelgan de `PLL0_SYSCLK2`. [D]

La aplicación de Korg **no** configura PLL, PSC ni pinmux: lo hace antes su
cargador (SBL). [K] Con hacktribe `dev` lo hace el loader. Freetribe solo lo
hace cuando se compila con `MAP=ocram`. [F]

### 2.2 Memoria

| Región | Dirección | Tamaño | Uso |
| --- | --- | --- | --- |
| RAM local del ARM | `0xFFFF0000` | 8 KB | Vectores (HIVECS) |
| RAM en chip | `0x80000000` | 128 KB | Loader de hacktribe y tabla de páginas en `0x80004000`–`0x80008000`: **no pisar** mientras la MMU la use. Libre desde ~`0x80009000` |
| DDR2 | `0xC0000000` | 64 MB | Freetribe, con el mapa por defecto |

Caché: 16 KB de instrucciones y 16 KB de datos, líneas de 32 bytes. Todo buffer
que use DMA necesita alineación a 32 bytes y limpiar o invalidar la caché. [D]

### 2.3 Periféricos que usa Korg

Del registro de accesos del firmware original: [K]

| Periférico | Uso | Configuración |
| --- | --- | --- |
| UART0 | Panel (MCU) | Divisor 100. Con sobremuestreo 13× da 115.385 baudios; Freetribe pide 115.200 |
| UART1 | MIDI por TRS | Divisor 300, 31.250 baudios |
| SPI0 | Pantalla | 5 MHz, 8 bits (`FMT0 = 0x11D08`). Freetribe usa 30 MHz |
| SPI1 | Flash y arranque del DSP | Flash 37,5 MHz (`0x10308`), DSP **6 MHz** (`0x11808`) |
| EMIFA CS2 | Datos con el DSP | `CE2CFG = 0x00200101`, sección 3.2 |
| MMCSD0 | Tarjeta SD | Sección 5 |
| USB0 | Dispositivo USB | Sección 6 |
| Timer 1 | 1 s a 24 MHz | Período `0x016E35FF` |
| Timer 3 | Contador libre a 150 MHz | Período `0x08F0D17F` |

**Korg no usa EDMA ni McASP.** Los pines de McASP0 están asignados, pero ningún
código toca el periférico. Usar EDMA es una mejora nuestra, así que no hay un
ejemplo que ya funcione en este equipo.

### 2.4 Interrupciones

| Evento AINTC | Periférico | Canal Korg [K] | Canal Freetribe [F] |
| --- | --- | --- | --- |
| 16 | MMCSD0 | 4 | 7 |
| 11, 12 | EDMA3 (fin, error) | – | 4 |
| 58 | USB0 | 3 | 8 |
| 53 | UART1 (MIDI) | 6 | 6 |
| 25 | UART0 (panel) | 7 | 7 |
| 56 | SPI1 (DSP) | – | 5 |
| 20 | SPI0 (LCD) | – | 8 |

Un canal más bajo tiene más prioridad. Los canales 0 y 1 son FIQ. [D]

### 2.5 EDMA3

`per_edma.c` usa el controlador 0. [F] Los canales están atados a eventos fijos: 16
es la lectura de la SD y 17 la escritura. [D] El canal 20 no tiene evento y se usa
para copias en memoria.

- La interrupción es **un solo pulso** al pasar de nada pendiente a algo pendiente.
  La rutina tiene que atender todo antes de salir. [D]
- No se puede contar con direcciones constantes (`SAM`, `DAM`): el periférico tiene
  que soportarlas. Para un registro se usan arreglos de 4 bytes con índice 0. [D]
- Los periféricos van en la cola 0 y las copias en la 1, que tiene su propio
  controlador de transferencia. Una copia larga no demora a un periférico.
- Un evento que llega sin nada para transferir es un **error**. La FIFO de la SD pide
  más datos después del último bloque escrito, así que el canal termina enlazado a un
  conjunto "dummy" (sólo algunos contadores en 0), que es una transferencia legal de 0
  bytes. [D]
- Los búferes que escribe el EDMA deben estar alineados a 32 bytes. Si no, comparten
  línea de caché con otras variables.

### 2.6 GPIO

| Pin | Función | Origen |
| --- | --- | --- |
| GP2[12] | `HWAIT` del DSP: alto = ocupado | [K][F] |
| GP2[15] | Selección del DSP en SPI1, manejada a mano por Korg | [K] |
| GP4[1] | Detección de tarjeta: bajo = hay tarjeta | [K] |
| GP4[0] | Traba de la tarjeta: alto = sólo lectura, o no hay tarjeta | [I] ver 5.3 |
| GP6[1] | `FRDY` del Host DMA: bajo = listo | [K][M] |
| GP6[9] | Reset de la pantalla | [F] |
| GP6[10] | Reset del DSP: bajo = en reset | [K][F] |
| GP6[3], [4], [5] | Luz de fondo roja, verde y azul | [F] |
| GP8[1] | Pantalla: comando o dato | [F] |
| GP6[8] | Saca de reset a la MCU del panel | [F] |
| GP6[2], GP7[10] | Reset y reloj del ADC, según comentarios del código | [F][?] |
| GP7[14] | Apagado | [F] |
| GP7[15] | Botón de encendido: bajo = apretado | [F] |
| GP8[15] | Se espera en alto durante el arranque, función desconocida | [F][?] |
| GP6[6], GP7[11], GP7[13], GP6[11] | Se activan al arrancar, función desconocida | [F][?] |

## 3. Enlace entre CPU y DSP

### 3.1 SPI1

La CPU es maestra y el DSP esclavo. Un byte de ida y uno de vuelta a la vez.

- El reloj no puede pasar de **SCLK / 4**. [D] El límite cambia según el momento:

  | Momento | SCLK del DSP | SPI máximo |
  | --- | --- | --- |
  | Arranque, con el PLL por defecto (×5, /4) | 30,72 MHz | **7,68 MHz** |
  | Kernel en marcha (×21, /4) | 129,024 MHz | **32,26 MHz** |

  Esto explica los 6 MHz de Korg.
- `HWAIT` avisa que el DSP no puede recibir. Hay que mirarlo antes de **cada**
  byte del arranque. [D]
- La flash comparte SPI1, con otra selección de chip. No puede haber una
  transferencia con el DSP y otra con la flash a la vez.
- En nuestro kernel, los mensajes son `[tipo][id][largo][datos…]` a 30 MHz. [F]

### 3.2 Host DMA Port por EMIFA

**Es el camino rápido, y el que usa Korg para mover datos en marcha.** [K] La CPU
escribe o lee directamente la memoria del DSP, y el DSP no gasta ciclos copiando.

> Corrección: antes se había concluido que SPI1 era el único enlace. Era
> incorrecto. Los dos extremos del Host DMA aparecen en el firmware de Korg.

**Conexión**

| CPU | DSP |
| --- | --- |
| EMIFA CS2, `0x60000000` | `HOST_ADDR = 0`: puerto de datos |
| EMIFA CS2, `0x60000002` | `HOST_ADDR = 1`: configuración (escritura) y `HOST_STATUS` (lectura) |
| GP6[1] | `HOST_ACK` / `FRDY` (PG12) |
| Datos de 16 bits | `HOST_D0`–`D15` (PH0–PH15), control en PG11–PG15 |

**Configuración de Korg**

- CPU: `CE2CFG = 0x00200101`: 16 bits; en escritura y lectura, setup 1, strobe 3 y
  hold 1 ciclos. Son 5 ciclos por acceso.
- DSP: `HOST_CONTROL = 0x345`: habilitado, 16 bits, little endian, modo
  interrupción (`FRDY`), lectura y escritura permitidas, `BDR = 0`.
- El puerto usa el canal **DMA1** del DSP.

**Secuencia de una escritura**, reconstruida de la rutina `0xC00146B4`:

1. Esperar a que `FRDY` esté en alto.
2. Leer `HOST_STATUS` hasta que `ALLOW_CNFG` (bit 7) sea 1.
3. Escribir siete palabras en `0x60000002`: `0x00AB`, dirección baja, dirección
   alta, `XCOUNT`, `XMODIFY`, `0`, `0`.
4. Esperar `DMA_RDY` (bit 0) o `FRDY` en bajo.
5. Por cada grupo de 16 palabras: esperar `FRDY` en bajo y escribir 16 veces en
   `0x60000000`.

**Reglas**

- El total debe ser **múltiplo de 16 palabras** (32 bytes). [D] Korg completa el
  final con un bloque de 16. [K]
- El bit 1 de la palabra de configuración es la dirección: `0xAB` escribe en el
  DSP. Para leer corresponde `0xA9`, el valor por defecto del manual. [D][I]
- La interrupción de fin en el DSP debe poner `DMA_CMPLT` (bit 3 de
  `HOST_STATUS`) para permitir la transferencia siguiente. [D]

- **Al leer, el último bloque de 16 palabras no pone `FIFOFULL`.** [M] Una palabra ya
  está en la salida y no llega otra que ocupe su lugar. `HOST_STATUS` vale `0x0003` en
  todos los bloques menos el último, que muestra `0x8001`: `HOSTRD_DONE` avisa que lo que
  queda en el FIFO es el final. Quien espere sólo `FIFOFULL` no termina nunca.

**Velocidad**: 5 ciclos a 100 MHz son 50 ns por palabra, 40 MB/s de pico, sin contar las
esperas. [I] En el equipo son **18 MB/s al escribir y 7 MB/s al leer**, sin errores. [M]
Audio estéreo de 32 bits a 48 kHz son 0,38 MB/s por sentido: un 2 % y un 5 % de eso.

**Interrupciones del DSP en Korg** [K]: fin de escritura por DMA1 (periférico 28,
IVG12) y **fin de lectura por `HOSTRD_DONE`** (periférico 50, bit 18 de
`SIC_IMASK1`, IVG8). Escribe `HOST_STATUS = 0`, `HOST_CONTROL = 0x344` y recién
después habilita con `0x345`.

**Una lectura detrás de una escritura puede devolver basura.** [D][I] El manual solo
pide mirar `ALLOW_CNFG` antes de configurar. Pero `DMA_RDY` y las marcas del FIFO
son de la transferencia anterior hasta que el DSP pone `DMA_CMPLT`. Nuestro driver
espera las dos cosas. En el emulador, sin esa espera los datos salen mal.

**`FRDY` no hace falta.** [D] `HOST_STATUS` tiene la misma información (`FIFOEMPTY`
y `FIFOFULL`), y leerlo no puede adelantarse a nuestras escrituras porque va por el
mismo bus.

**Drivers** [F]: `dev_dsp_host.c` en la CPU y `per_hostdp.c` en el DSP.

**EDMA con `FRDY`** [?]: GP6[1] es del banco 6 de GPIO, que es el evento 16 del
segundo EDMA. En teoría cada bloque podría salir solo, sin la CPU. El manual no
aclara si cada flanco genera un evento cuando quedó otro pendiente, así que no se
usa hasta probarlo en el equipo.

**Servicio `svc_ipc`** [F]: lectura y escritura de cualquier dirección del DSP para las
aplicaciones y para el resto del kernel. Todo lo que usa el puerto pasa por acá, también
el audio, así que se puede usar a la vez que USB, archivos y grabación, y desde varias
tareas.

| Función | Qué hace |
| --- | --- |
| `svc_ipc_open` | Prepara el puerto. Da `ERROR` hasta que el DSP lo habilita |
| `svc_ipc_read`, `svc_ipc_write` | Vuelven con todos los datos ya copiados |
| `svc_ipc_submit` | Pone un pedido en cola y vuelve. Avisa con `done` y un callback |

- Los largos son múltiplos de 32 bytes y los búferes de la CPU están alineados a 2.
- El puerto queda libre cada 1 KB (unos 55 µs), así que un envío largo no corta el audio.
- La cola mueve hasta 8 KB por vuelta del kernel, unos 0,43 ms en el emulador.
- Los callbacks corren fuera de interrupción y pueden volver a pedir.
- Si el DSP no contesta, cada pedido termina con `ERROR` y sigue el próximo.
- Siempre empieza la CPU. Para que el DSP ofrezca datos, el módulo deja una dirección en
  un parámetro y la CPU la lee. El DSP no puede empezar una transferencia por su cuenta.

### 3.3 Audio entre CPU y DSP

Dos anillos de 512 cuadros (10,7 ms) en la memoria L1 B del DSP, uno para cada
sentido, en `ft_audio_link.h`. [F] La CPU los lee y escribe por Host DMA y el DSP no
copia nada para el enlace.

- El DSP **suma** lo que llega de la CPU a la salida del módulo, con saturación.
- El DSP envía la salida del módulo **antes** de esa suma, para no devolverle a la
  computadora su propio audio.
- Los contadores son de 16 bits porque el puerto mueve 16 bits por vez: así nunca se
  leen a medio actualizar.
- La CPU pregunta la dirección con el mensaje `SYSTEM_GET_AUDIO_LINK`.
- Apagado cuesta una comparación por bloque.
- Cada sentido tiene **un solo dueño** por vez (`svc_audio_link_claim` y `release`): un
  archivo y el USB no se pisan, y se puede reproducir un archivo mientras la
  computadora graba.

## 4. DSP: ADSP-BF523

### 4.1 Relojes

| Reloj | Valor | Origen |
| --- | --- | --- |
| CLKIN | 24,576 MHz (512 × 48 kHz) | [I] ver abajo, [M] |
| CCLK | 516,096 MHz | `PLL_CTL = 0x2A00`, multiplicador 21 [K][F][M] |
| SCLK | 129,024 MHz | `PLL_DIV = 4` [K][F] |

De dónde sale CLKIN: Korg pone el refresco de la SDRAM en `0x7D6` = 2006. La
fórmula del manual es `SCLK × 64 ms / filas − (tRAS + tRP)`. Con 24,576 MHz y 4096
filas da **2006,00** exacto. Con 24 MHz da 1958,75 y con 25 MHz, 2040,78.

**Presupuesto de cálculo** [I], con audio a 48 kHz:

- 10.752 ciclos por muestra estéreo.
- 172.032 ciclos por bloque de 16 muestras (333 µs).

### 4.2 Memoria

| Región | Dirección | Tamaño |
| --- | --- | --- |
| L1 instrucciones | `0xFFA00000` | 48 KB |
| L1 instrucciones o caché | `0xFFA10000` | 16 KB |
| L1 datos A | `0xFF800000` | 32 KB |
| L1 datos B | `0xFF900000` | 32 KB |
| L1 scratch (pila) | `0xFFB00000` | 4 KB |
| SDRAM | `0x00000000` | 32 MB |

Los 32 MB están confirmados por dos lados en el código de Korg: la prueba de
memoria del arranque recorre direcciones hasta `0x01000000`, y las tablas de
protección cubren `0x00000000`–`0x01FFFFFF`. [K]

SDRAM: `SDBCTL = 0x13` (32 MB, 9 bits de columna) y `SDGCTL = 0xC09199CD` (CL 3,
tRAS 7, tRP 3, tRCD 3, tWR 2). Freetribe usa los mismos tiempos. [K][F]

### 4.3 Audio

- SPORT0, DMA3 para recibir y DMA4 para transmitir. Palabras de 32 bits,
  estéreo. El reloj y la sincronía de trama vienen de afuera. [F]
- Tres buffers en anillo por sentido, bloques de `DSP_BLOCK_SIZE` = 16 muestras,
  sin intercalar: 16 izquierdas y después 16 derechas. [F]
- Los buffers de DMA están en el banco B, para que no compitan con las
  variables del módulo, que están en el A. [F]
- Interrupciones: IVG7 errores de DMA, IVG9 audio, IVG11 SPI. [F]

`module_process(in, out)` recibe **un bloque entero**. Un módulo que escribe una
sola muestra por llamada deja mudas las demás. No hay adaptador, por decisión de
diseño.

### 4.4 Compilador

`bfin-elf-gcc` 4.3: no tiene LTO. `-O2` genera bucles de hardware (`LSETUP`) y
`-O3` desenrolla los bucles fijos de 16 vueltas.

## 5. Tarjeta SD

| Dato | Valor | Origen |
| --- | --- | --- |
| Controlador | MMCSD0, `0x01C40000` | [K] |
| Reloj de entrada | 150 MHz | [K][D] |
| Identificación | 399 kHz (`MMCCLK = 0x35D`) | [K] |
| Transferencia de Korg | **12,5 MHz** (`MMCCLK = 0x105`), bus de 4 bits | [K] |
| FIFO | 64 bytes, bloques de 512 | [K] |
| Límite del AM1802 | 52 MHz a 1,3 V, 50 MHz a 1,2 V | [D] |

Divisores posibles: `150 / (2 × (CLKRT + 1))`.

| `CLKRT` | Reloj | Pico con 4 bits | Modo |
| --- | --- | --- | --- |
| 5 | 12,5 MHz | 6,25 MB/s | El de Korg |
| 2 | 25 MHz | 12,5 MB/s | Normal, su máximo |
| 1 | 37,5 MHz | 18,75 MB/s | High speed, necesita `CMD6` |

37,5 MHz es el máximo alcanzable: el divisor siguiente da 75 MHz, fuera de
especificación. Es el triple que Korg. Que las pistas de la placa lo aguanten
está confirmado con una SDHC de 32 GB: 4 MB escritos y leídos sin errores ni
reintentos. [M] El driver igual baja de velocidad si hay errores de CRC.

| A 37,5 MHz, con FatFs | Velocidad |
| --- | --- |
| Escribir | 11,3 a 11,9 MB/s [M] |
| Leer | 15,7 MB/s [M] |

La tarjeta tiene que estar en FAT16 o FAT32: exFAT no está habilitado en FatFs. El
formato que hace hacktribe sirve. [M]

### 5.1 Capas de Freetribe

| Archivo | Qué hace |
| --- | --- |
| `per_mmcsd` | Un comando por vez, con o sin datos. EDMA mueve los datos |
| `dev_sd` | Identifica la tarjeta, elige la velocidad y tiene la cola de pedidos |
| `svc_storage` | FatFs: montar, leer y guardar archivos enteros |
| `svc_stream` | Lectura y escritura continua de archivos |
| `svc_audio_file` | Reproduce y graba WAV contra el DSP |

**Nadie espera a la tarjeta.** Las interrupciones llevan cada pedido de punta a punta
y empiezan el siguiente. Las funciones que esperan (las que usa FatFs) ponen su pedido
en la misma cola, así que se puede abrir un archivo mientras se graba otro. Los
errores quedan para `dev_sd_task`, fuera de interrupción: tres intentos por velocidad y
después baja a la siguiente.

Detalles del controlador:

- Leer `MMCST0` lo borra, así que lo visto se acumula en una variable.
- No está claro en el manual que `BSYDNE` llegue siempre después de un comando con
  ocupado, y otros drivers no lo usan. Si llega se aprovecha, pero la última palabra la
  tiene el estado de la tarjeta (`CMD13`). [?]
- Algunas tarjetas no confirman una escritura de varios bloques hasta recibir
  `CMD12` (TRM 20.2.9.7.8). La primera vez se detecta por tiempo (1 s) y desde ahí se
  usa `TRNDNE` en vez de `DATDNE`. [D]

### 5.2 Streaming

- La **ubicación del archivo** se busca una sola vez, al abrirlo (hasta 256
  fragmentos). Para grabar, el espacio se reserva por adelantado y en lo posible
  contiguo. Durante el streaming nunca se lee ni se escribe la FAT.
- Los datos van directo entre la tarjeta y un búfer circular, en bloques de 32 KB: unas
  3 interrupciones por lectura y 6 o 7 por escritura, si el archivo es contiguo.
- **La caché se mantiene desde la tarea**, al liberar lo leído o al entregar lo escrito,
  y nunca desde la interrupción.
- Al cerrar una grabación se devuelve el espacio que sobró y se corrige el encabezado. Si
  se corta la corriente, el archivo queda con el largo reservado y se puede abrir.
- `svc_audio_file` usa 256 KB por sentido: 0,9 s a 24 bits estéreo. Las tarjetas pueden
  detenerse cientos de milisegundos.

Medido en el emulador, reproduciendo y grabando estéreo a la vez, con pausas de 300 ms de
la tarjeta: ningún corte y ningún cuadro perdido. A 24 bits en los dos sentidos la CPU
ejecuta 5,2 millones de instrucciones por segundo (release), el **1,7 %** de 300 millones.
Más de la mitad es mover el audio por Host DMA con la CPU; la tarjeta casi no cuesta. Las
esperas de bus y los fallos de caché no están incluidos: hay que medirlos en el equipo.

### 5.3 Pines

Son las dos llaves del zócalo. En Freetribe, `dev_sd_inserted` y `dev_sd_protected`.

- **GP4[1] es la detección de tarjeta: 0 = puesta.** [K] Los métodos del driver de Korg
  la miran primero y vuelven con error si vale 1 (`0xC001C9DC`). La prueba de fábrica
  (`0xC0076060`) da "Card Inserted Error" si vale 0 antes de pedir la tarjeta, la espera
  en 0 después de "Card Insert and Enter" y en 1 después de "Card Removal".
- **GP4[0] es la traba de sólo lectura.** [I] La lee otro método de la misma clase
  (`0xC0016DB8`), y el firmware tiene el mensaje "Card Write Protected". Sin tarjeta, la
  prueba de fábrica la espera en 1. No se probó moviendo la traba; el kernel no la usa.
- En el equipo valen 0 las dos con una tarjeta puesta y sin traba. [M]

### 5.4 Lecturas que fallaron una vez: causa sin conocer

[M] El 29/12/2026, después de sacar la tarjeta para copiarle un archivo y volver a ponerla:

| Dónde | Qué pasó |
|---|---|
| Launcher, primera lectura | `Card has no FAT`. La siguiente, 7 s después, leyó bien la lista |
| Launcher, abrir `VIBETRIBE.BIN` | Falló a los 0,8 s y de nuevo a los 0,1 s. Un minuto después anduvo |
| Diagnóstico, archivo de 4 MB | Escribió y leyó sin errores ni reintentos |
| Diagnóstico, comparar `FLASH.BIN` | Se cortó a los 11 s de 15. Enseguida guardó `DIAG.TXT` bien |

La misma tarjeta había dado 0 errores en todas las corridas anteriores, con el mismo driver.
Los 0,8 s coinciden con los 0,75 s que `dev_sd` espera a que la tarjeta vuelva de un error. [I]
La causa no se conoce. [?] El driver sólo contaba los reintentos; ahora guarda los últimos 16
errores (`dev_sd_error`): comando, `MMCST0`, bloque, reloj, estado de la tarjeta, cuánto tardó
en contestar y si la llave del zócalo la veía. El launcher los manda por MIDI, y el diagnóstico
los muestra después de leer 64 MB varias veces a 37,5, 25 y 12,5 MHz.

[M] El mismo día, con el launcher instalado, la misma tarjeta dio 0 errores: abrió la aplicación
al primer intento, leyó 384 MB a las tres velocidades y comparó los 16 MB de `FLASH.BIN`. No se
repitió, así que sigue sin saberse la causa. En la corrida que falló la tarjeta se había puesto
con el equipo prendido. [?]

## 6. USB

- Controlador USB0 (MUSB, USB 2.0 OTG), interrupción 58. [K]
- PHY: `CFGCHIP2 = 0x4972`: modo dispositivo forzado, reloj interno de 24 MHz, PLL
  encendido, detección de sesión y VBUS. Después se espera `PHYCLKGD` (bit 17). [K]
- **Alta velocidad (480 Mbit/s) habilitada**: Korg pone `HSEN` y `ENSUSPM` con
  `POWER |= 0x21`. [K]
- Orden de inicio: `CTRLR = 1` (reset, esperar a que el bit 0 vuelva a 0), PHY,
  `POWER`, interrupciones. [K]
- Para habilitar interrupciones se escribe `INTMSKSETR`, en **`+0x30`**. [D]
- Los registros de interrupción del núcleo (`INTRUSB`, `INTRTX`, `INTRRX`) **no se leen**
  en este modo: leerlos borra eventos. Se usan los del envoltorio de TI, y al terminar hay
  que escribir `EOIR`, o no llega ninguna interrupción más. [D]
- Con el modo dispositivo forzado, desenchufar el cable se ve como una suspensión. [D][I]

### 6.1 Capas de Freetribe

| Capa | Qué hace |
| --- | --- |
| `per_usb` | PHY, registros, FIFO y endpoints isócronos |
| `dev_usb` | Lo común a cualquier dispositivo: identificarse, dirección, configuración |
| `svc_usb_audio` | Placa de sonido |

Un dispositivo nuevo sólo tiene que dar sus descriptores y cinco funciones
(`t_usb_device`). Hay uno activo por vez, y no se aceptan todavía pedidos con datos de la
computadora hacia el equipo por el endpoint de control.

### 6.2 Audio USB

`svc_usb_audio_start(USB_AUDIO_LATENCY_DEFAULT)` convierte al equipo en una placa de
sonido USB Audio Class 1, sin drivers: 2 entradas y 2 salidas de **24 bits a 48 kHz**.
Ninguna aplicación lo enciende sola.

```
computadora ⇄ FIFO ⇄ interrupción (1 ms) ⇄ anillo ⇄ tarea ⇄ svc_audio_link ⇄ DSP
```

- **Manda el reloj del códec.** El endpoint es asíncrono: cada 8 ms se le dice a la
  computadora cuántos cuadros por milisegundo hacen falta (formato 10.14) según lo que hay
  acumulado, y hacia la computadora salen paquetes de 47 a 49 cuadros. Nada se remuestrea.
- **Velocidad completa (12 Mbit/s) y no alta.** El audio ocupa 2,3 Mbit/s por sentido. En
  alta velocidad el aviso de trama llega 8 veces por milisegundo.
- **FIFO doble** e `ISOUPDATE`: la interrupción puede llegar casi 1 ms tarde.
- **Sin DMA**: el manual dice que no conviene en endpoints isócronos. Son unas 150
  lecturas o escrituras de 32 bits por milisegundo.
- **Latencia** elegible de 128 a 384 cuadros (2,7 a 8 ms), 256 por defecto. Con menos de
  256 el kernel tiene que correr cada 1 ms: conviene usar tareas.
- Si algo se atrasa se cuenta un corte, se descarta lo viejo y la latencia vuelve a la
  pedida. Lo mismo si la computadora ignora la realimentación.
- Si un archivo está usando un sentido, el USB espera y lo toma cuando queda libre.

| Endpoint | Uso | Paquete | FIFO |
| --- | --- | --- | --- |
| EP0 | Control | 64 | 64 |
| EP1 OUT | Audio hacia el equipo | 294 | 2 × 512 |
| EP1 IN | Realimentación | 3 | 8 |
| EP2 IN | Audio hacia la computadora | 294 | 2 × 512 |

Medido en el emulador, con los dos sentidos a la vez: ningún cuadro perdido ni repetido con
2500 ppm de diferencia entre relojes, y 5,5 millones de instrucciones por segundo
(release), el **1,9 %** de 300 millones. Los tiempos de bus no están incluidos.

**Identificador**: `0x1C1C:0x0010`, el mismo que usaban las pruebas anteriores de audio
USB, con versión 2.00. No está asignado al proyecto. Antes de publicar hay que pedir uno,
por ejemplo en pid.codes.

## 7. Carga del firmware

**hacktribe, rama `dev`**: `execute_freetribe.py` envía el binario por **MIDI TRS,
no por USB**. El loader corre en RAM en chip, configura DDR, caché y MMU, copia a
`0xC0000000` y salta ahí.

- Son 256 bytes por mensaje, unos 100 ms cada uno. [I] 70 KB tardan alrededor de
  medio minuto.
- El binario tiene que estar enlazado en `0xC0000000`.

**`SYSTEM.VSB`**: cabecera de `0x100` bytes (`KORG SYSTEM FILE`, `E2S`, `SYSTEM`)
y después la imagen de la CPU. [K]

**Imagen del DSP dentro del firmware de Korg**: `0xC00F9E10`, 271.008 bytes,
formato de arranque de Analog. El primer programa solo configura PLL y SDRAM; el
segundo es la aplicación. [K]

### 7.1 Arranque desde la flash

Sin el equipo, esto sale de la guía de recuperación de hacktribe y de `SYSTEM.VSB` 2.02:

1. La ROM del AM1802 lee de la flash un segundo cargador y lo pone en `0x80000000`.
2. Ese cargador copia los 2 MB de la aplicación de la flash a `0xC0000000` y salta ahí.
3. La actualización por tarjeta la hace la **aplicación**, no el cargador. Escribe en la
   flash `SYSTEM.VSB` desde el byte `0x100`.

Por eso el cargador (`BOOT.VSB` en el firmware de Korg) no se toca nunca: es lo único que
no se puede recuperar sin abrir el equipo. Y si la aplicación no llega a arrancar, volver
atrás necesita JTAG.

Datos de la imagen de 2 MB: [K]

- La primera instrucción carga el PC desde `0xC0000020`, que apunta a `0xC0000070`.
  Cambiar esa palabra alcanza para ejecutar algo antes, sin tocar más código.
- Hay **368 KB libres** desde `0x1A3000`, en la imagen original y también en la de
  hacktribe. El firmware de diagnóstico entero ocupa 100 KB.
- Los últimos 16 bytes (`KORG`, la versión y `b6e3`) son iguales en la imagen de
  hacktribe, que tiene 68.905 bytes distintos y se instala bien.

**Mapa de la flash**, según las funciones de actualización de Korg. La dirección es un
índice por 64 KB: [K]

| Desde | Hasta | Contenido |
|---|---|---|
| `0x000000` | `0x01FFFF` | Sector de arranque: el segundo cargador, en formato AIS |
| `0x020000` | `0x21FFFF` | Aplicación, los 2 MB de `SYSTEM.VSB` |
| `0x220000` | `0x6AFFFF` | Datos |
| `0x750000` | `0x7DFFFF` | Datos |

El chip es de **16 MB**: identificador `C2 20 18`. [M] La zona de la aplicación del equipo
es igual byte a byte a hacktribe `dev`, y la que usa la sección 7.3 está vacía.

**Actualización con `SYSTEM.VSB`**: controla el título, el nombre `SYSTEM`, el equipo, el
tamaño y que la versión no sea menor. No se ve ningún control del contenido. Escribe desde
`0x020000`, relee y compara: no toca el sector de arranque. [K]

**Lo que ya ofrece hacktribe `dev`** por SysEx, con la aplicación andando: leer y escribir
RAM (`0x52`, `0x53`), leer flash (`0x55`), escribir flash (`0x56`), ejecutar una dirección
(`0x57`) y pasar al cargador (`0x58`). Tiene 375 KB vacíos desde `0xC01A2100`. Código
guardado ahí y lanzado con `0x57` no cambia nada del arranque.

### 7.2 El cargador de vanasoft23

Rama `bootloader-mess` de `github.com/vanasoft23/freetribe` (commit `3a0581f`), sólo leída.
**Reemplaza el sector de arranque**. Tiene menú con archivos de la tarjeta, copia de toda la
flash a la tarjeta, USB (consola, DFU y depuración con GDB) y paso al firmware de Korg.

Sirve como referencia:

- Coincide con el mapa: aplicación en `0x020000`, sector de arranque de 128 KB.
- Estado que espera el firmware de Korg al arrancar: caché y MMU activas, `0x00000000`
  apuntando a la DDR, copia de la DDR sin caché en `0xC4000000`, vectores en `0x00000000`,
  `AINTC_VBR` en `0xC0000000`, `PINMUX5` en `0x81118188`, GPIO0 y GPIO1 como entradas, y
  LCD, USB, UART0 y tarjeta apagados.

Problemas, leyendo el código:

| Problema | Dónde | Efecto |
|---|---|---|
| Cambia el byte `0xC0025E4F` antes de saltar | `handoff.c` | En la 2.02 del sampler y en hacktribe `dev` ahí está el `pop` de otra función. Queda un salto a `0xBEF85E94` |
| La sección mide 131.022 bytes y no se rellena a múltiplo de 4 | `boot_section.c` | Según TI (SPRABA5D, 4.1) la ROM saltea 2 bytes de más y no reconoce el comando siguiente: no arrancaría |
| Si falla la escritura y también la reparación, avisa «You can safely reboot» | `ui_controller.c` | Reiniciar en ese momento deja el equipo sin arranque |
| La detección del tipo de archivo está comentada | `firmware.c` | Usa datos sin inicializar, y un `.VSB` se carga con su cabecera |


### 7.3 Nuestro programa dentro de hacktribe

`make firmware` arma `build/SYSTEM.VSB`: hacktribe `dev` con el lanzador en la zona vacía de
`0xC01A2100`. Fuera de ella cambian sólo 7 palabras, las de una opción del menú. Las
aplicaciones no van dentro de hacktribe, están en la tarjeta:

```
hacktribe → DATA UTILITY → FREETRIBE APPS → lista de FREETRIBE/*.BIN → la elegida
```

| Parte | Qué es | Dónde queda |
|---|---|---|
| `cpu/launcher/menu.S` | La opción del menú | `0xC01FFB00`, en la flash |
| `cpu/launcher/launcher.S` | Reemplaza lo que está corriendo por un programa | `0xC01A2100`, en la flash |
| `cpu/src/apps/launcher` | Aplicación de Freetribe que muestra la lista | A continuación, en la flash |
| `FREETRIBE/NOMBRE.BIN` | El `cpu.bin` de cualquier aplicación, sin cambios | Tarjeta |

En la lista, el encoder elige, ENTER arranca y EXIT vuelve a leer la tarjeta. El launcher lee
el archivo entero en `0xC1000000`, le pone delante el mismo `launcher.S` y lo ejecuta. No
escribe nada en la tarjeta ni en la flash. Para volver a hacktribe hay que apagar y prender.

- **El arranque es el de siempre.** Lo nuestro corre sólo si se elige en el menú o se lo pide
  con el comando `0x57`. Si se cuelga, apagar y prender alcanza para volver a hacktribe.
- El lanzador controla primero el CRC del programa. Si está mal, vuelve a hacktribe sin
  haber cambiado nada.
- Después no hay vuelta: corta interrupciones y DMA, baja la caché a memoria, copia el
  programa a `0xC0000000` y deja MMU, cachés y vectores igual que el cargador SysEx.
- `tools/package.py` exige que la imagen base sea la que describe el repo de hacktribe, y
  compara el resultado byte a byte.

| Comando | Qué hace | Escribe la flash |
|---|---|---|
| `make card APP=... MODULE=...` | Compila y deja `build/FREETRIBE/APP.BIN`, para la tarjeta | No |
| `make launcher` | Compila el launcher y la opción del menú | No |
| `make diag` | Compila el diagnóstico | No |
| `make try PORT=...` | Pone el diagnóstico en esa zona de la **RAM** y lo lanza | No |
| `make firmware` | Arma `build/SYSTEM.VSB` | No, se instala aparte |
| `make launch PORT=...` | Lanza lo que quedó instalado | No |
| `make menu PORT=...` | Pone launcher y opción del menú en la **RAM**, hasta apagar | No |

**Opción FREETRIBE APPS en DATA UTILITY.** Está después de SOFTWARE UPDATE y pide confirmación.
[M] Probada en el equipo desde la RAM, el 29/12/2026: abrió el launcher, listó la tarjeta y
arrancó `VIBETRIBE.BIN`, después de varias lecturas que fallaron, ver 5.4. El mismo día se
instaló en la flash con SOFTWARE UPDATE: hacktribe arrancó como siempre y todo el camino anduvo
al primer intento, con 0 errores en el informe. No cambió ningún byte del arranque ni de los datos.

- La página guarda en `+32` el número de la opción: 0 a 13 las del menú, 14 a 39 los pasos que
  siguen. [K] Se agregan 40, la opción, y 41, su pregunta.
- `0xC00E31F8` es la tabla de funciones de la página: destruir, borrar, salir, anterior (`+16`),
  siguiente (`+20`) y Enter (`+24`). [K] Seis entradas apuntan a funciones nuestras, que
  derivan a las originales todo lo que no es de esta opción. La séptima palabra es un salto en
  la función que dibuja, `0xC0061A30`.
- Con el secuenciador andando no aparece: ahí hacktribe sólo ofrece tres opciones.
- Si el programa falta o está dañado muestra `Invalid Data` y hacktribe sigue.
- `test/test_menu.py` compara cada opción con el original, corriendo el código de hacktribe.
- `test/test_apps.py` prueba el launcher: tarjetas, listas, archivos que no sirven, y el camino
  completo desde el menú hasta que arranca otra aplicación.

La primera vez, el diagnóstico copia toda la flash a `FLASH.BIN` en la tarjeta y la relee
para controlarla. Si el archivo ya existe no lo toca: cuenta los bytes que cambiaron desde
entonces en el sector de arranque, el firmware y los datos.

**Probado en el equipo, desde la RAM** [M]: el lanzador saltó desde hacktribe `dev`, Freetribe
arrancó y el diagnóstico completo dio 0 errores. En un intento anterior faltaba un bloque:
el lanzador vio que el CRC no coincidía y volvió a hacktribe, que siguió andando. Eran los
mismos bytes que lleva `SYSTEM.VSB`.

**Probado instalado en la flash** [M], el 29/12/2026: se instaló con SOFTWARE UPDATE,
hacktribe arrancó como siempre y `load.py --installed` lanzó el diagnóstico, con 0 errores.
Contra la copia anterior de la flash cambiaron 99.868 bytes de la aplicación, justo los
esperados, y ninguno del sector de arranque ni de los datos.

- El actualizador sólo busca `KORG/hacktribe/System/SYSTEM.VSB`. Con otro nombre no lo ve. [K]

- `make try` tarda cerca de un minuto. Mientras tanto hacktribe muestra `Working...`.
- hacktribe contesta `0x21` si guardó el bloque y `0x26` si no, con `Receive MIDI Error` en
  la pantalla. Rechazó un último bloque de 1504 bytes después de 50 de 2048, y lo aceptó
  completado a 2048. La razón no se conoce [?], así que `load.py` manda todos iguales.
- La copia sin caché de la DDR en `0xC4000000` existe y es lo que usa `load.py`. [M]

`make -C test diag` prueba todo en el emulador, desde el código de hacktribe que atiende
`0x57`.

`build/SYSTEM.VSB` contiene firmware de Korg, no es para publicar.

## 8. Kernel de Freetribe

### 8.1 Capas

```
apps  →  services (svc_*)  →  devices (dev_*)  →  peripherals (per_*)  →  TI CSL
```

`main` llama por turnos a `knl_main_task` y a la tarea de la aplicación. Una
aplicación que tarda demora a todos los servicios, salvo que use tareas (8.4). [F]

Un servicio que necesita atención periódica se anota con `svc_background_add` cuando
empieza a usarse. Así las aplicaciones que no usan, por ejemplo, la SD no la enlazan ni
gastan tiempo en ella.

### 8.2 Compilación

Se compila con la imagen Docker del proyecto (`bangcorrupt/freetribe`, GCC
12.2.1 para la CPU).

| Comando | Resultado |
| --- | --- |
| `make APP=x MODULE=y` | Desarrollo: `-Og -g3`, `cpu/build/` |
| `make RELEASE=1 APP=x MODULE=y` | Entrega: `-O2` con LTO, `cpu/build/release/` |
| `MAP=ocram` | Corre en RAM en chip (128 KB) y configura todo el hardware |

`libc_syscalls.c` se compila sin LTO: con LTO el enlazador descarta `_sbrk`.

### 8.3 Pruebas sin equipo

`make test` compila un firmware de prueba (`test/app`) con la imagen Docker del
proyecto, en desarrollo y release, y lo corre en un emulador (`test/emu`): Unicorn
ejecuta el ARM926 y los periféricos están modelados en Python según el manual.
Hace falta el paquete de Python `unicorn`.

Sirve para lógica, secuencias de registros, interrupciones y contenido de los
datos. Todo lo que se prueba está en esa única aplicación. Los archivos que escribe el firmware se controlan con `fsck.fat` y con un lector
de FAT independiente. **No mide velocidad**: no modela caché ni tiempos de bus. Sí hay un
verificador de coherencia (`test/emu/cache.py`) que supone el peor caso para cada línea
de los búferes y avisa si falta limpiar o invalidar la caché. Los modelos salen
de los mismos manuales que el código, así que un error de interpretación del
manual puede estar en los dos lados. Nada de esto reemplaza al equipo.

### 8.4 Scheduler

Está en `cpu/src/kernel/rtos` y tiene la interfaz de FreeRTOS V11: los mismos
encabezados, nombres y resultados. Sirve la documentación de FreeRTOS.

**Cómo se usa.** La aplicación crea sus tareas en `app_init`. Cuando termina, el kernel
arranca el scheduler solo; `vTaskStartScheduler` también existe, y a diferencia del
original vuelve. El bucle principal pasa a ser una tarea más, `main`, con prioridad 0:
`app_run` y los servicios siguen igual, y cualquier tarea con más prioridad los
interrumpe. Una aplicación sin tareas no enlaza nada de esto y sólo paga 4 instrucciones
por interrupción y una comparación por milisegundo.

**Cómo funciona.**

- Una lista por prioridad (31) y una palabra con un bit por lista. La siguiente se
  encuentra con un `CLZ`, no importa cuántas tareas haya.
- Una tarea que espera por su cuenta guarda sólo `r4-r11` y la dirección (10
  palabras). Una interrumpida guarda todo (17). La primera palabra dice cuál es.
- El cambio desde una interrupción se hace a la salida de `IRQHandler`: si
  `g_rtos_switch` no es 0, salta ahí en vez de volver. No hace falta
  `portYIELD_FROM_ISR`, aunque se acepta.
- Las secciones críticas enmascaran IRQ. Son cortas; lo que más tarda es insertar en
  orden en la lista de esperas, que crece con la cantidad de tareas esperando.
- `malloc` y `free` se pueden usar desde cualquier tarea.
- El tiempo de cada tarea se mide con el timer 3, a 150 MHz, no por ticks.

**Costo**, en instrucciones, compilado en release y medido en el emulador:

| | Freetribe | FreeRTOS V11.3.3 |
| --- | --- | --- |
| Avisar a otra tarea y cambiar a ella | 170 | 187 |
| Tomar y devolver un mutex | 144 | 166 |
| Esperar y volver a la anterior | 126 | 363, incluye ceder la tarea `IDLE` |
| Tick sin nada que hacer | 72 | no medido |

El tick agrega 72 000 instrucciones por segundo, el 0,02 % de la CPU. Son
instrucciones y no ciclos. En el equipo, avisar a otra tarea y cambiar a ella cuesta
**311 ciclos**, 1 µs, y todas las interrupciones juntas usan el 0,2 % de la CPU. [M]

**Diferencias con FreeRTOS**, a propósito:

- Una tarea interrumpida por otra de más prioridad sigue primera entre las de su
  nivel. En FreeRTOS pasa al final.
- La prioridad que presta un mutex pasa de una tarea a otra si están encadenadas, y se
  recalcula en el momento cuando alguien deja de esperar, o si se devuelven varios.
- `xEventGroupSetBitsFromISR` actúa en el momento, sin pasar por la tarea de timers.
- La tarea de timers se crea la primera vez que se usa uno.
- No hay conjuntos de colas (*queue sets*), corrutinas, MPU ni modo sin tick.
- No corre con `NESTED_INTERRUPTS`.

**Cómo se comprobó.** `test/app/rtos_random.c` son seis tareas, timers e
interrupciones que usan toda la interfaz al azar; el tiempo sólo avanza cuando nadie
puede correr, así que lo que pasa depende sólo de la semilla. El mismo programa se
compila con el FreeRTOS original y los dos registros tienen que ser idénticos.
`make test` compara con los resultados guardados en `test/reference/expected.txt`, y
`make -C test reference FREERTOS=carpeta` los vuelve a generar. Aparte hay pruebas de
tiempo, de registros y de carga con interrupciones en cualquier instrucción.

**Servicios y tareas.** Los servicios llegan al scheduler por los ganchos de
`knl_sched.h` (`knl_lock`, `knl_wait`, `knl_suspend`), que no hacen nada si no hay tareas.

- Se pueden usar desde varias tareas a la vez: `svc_storage`, FatFs (`f_*`),
  `dev_sd`, `svc_audio_file`, `svc_audio_link`, los mensajes al DSP y MIDI, y los LED.
  Cada `t_stream` es de una sola tarea.
- Quien espera a la tarjeta duerme, y la CPU queda para las demás. Lo despierta la
  interrupción que termina la transferencia.
- Lo que se anota con `svc_background_add` pasa a una tarea propia, `services`, con
  prioridad 15 (`configSERVICE_TASK_PRIORITY`). Así la reproducción y la grabación no
  dependen del bucle principal. Una tarea que calcula audio con plazos más cortos
  debe tener más prioridad que esa; el resto, menos.
- El panel, MIDI, la pantalla y las respuestas del DSP se siguen atendiendo en el bucle
  principal, y ahí se llaman las funciones de la aplicación. Si otras tareas no le dejan
  CPU, eso se detiene. El enlace de audio también necesita que corra una vez, para abrirse.
- Una tarea que abre archivos necesita una pila de 768 palabras o más: FatFs usa hasta
  700 bytes en una función. `printf` no se puede usar desde dos tareas a la vez.

Opciones: un archivo `app_rtos_config.h` en la carpeta de la aplicación cambia cualquiera
de `FreeRTOSConfig.h`.

## 9. Errores encontrados

### Corregidos

| Error | Dónde | Efecto |
| --- | --- | --- |
| Los mensajes por SPI1 iban a 50 MHz, máximo 32,26 | `dev_dsp.c` | Fuera de especificación |
| **El arranque del DSP iba a 50 MHz, máximo 7,68**. Ahora 6, como Korg | `dev_dsp.c` | Funcionaba fuera de especificación |
| En el arranque se podía mandar un byte sin que el DSP hubiera leído el anterior | `per_spi.c` | `HWAIT` se miraba con un byte todavía en camino |
| L1 de instrucciones declarada con más de 48 KB | `dsp.lds` | Un módulo grande enlazaba sobre memoria inexistente |
| El contador de ciclos se habilitaba en `SYSCR` en vez de `SYSCFG` | `init.c` | Se escribía un registro de arranque ajeno |
| La SDRAM del DSP se refrescaba cada 128 ms | `init.c` | Ver abajo |
| Se respondía por SPI con el byte viejo | `per_spi.c` | Se perdían bytes de respuesta |
| El DSP perdía mensajes si la cola se llenaba | `dev_cpu_spi.c` | Ahora frena a la CPU con `HWAIT` |
| `wave2` escribía 2 de las 32 muestras del bloque | `wave2.c` | Audio incorrecto |
| `timer_init` registraba siempre la interrupción del timer 0 | `per_timer.c` | Iniciar `svc_clock` (timer 2) apagaba el tick del sistema |
| `flash_erase` repetía según la dirección y no según el largo | `dev_flash.c` | **Habría borrado la flash desde ahí hasta el final** |
| `flash_write` copiaba hasta el fin del sector aunque el dato fuera más corto | `dev_flash.c` | Leía de más y escribía basura en la flash |
| La flash no tenía selección de chip y su envío y recepción estaban vacíos | `dev_flash.c` | No funcionaba; ninguna app la usa |
| La pila de interrupciones tenía 256 bytes | `init.S` | El driver de la SD usa 200. Ahora 1 KB |
| Nadie llamaba a los constructores de objetos globales de C++ | `startup.c`, `cpu.lds` | Un objeto global quedaba sin iniciar |
| La flash y el DSP podían usar SPI1 a la vez | `dev_dsp.c` | Ahora hay turnos: `dev_dsp_spi_acquire` y `release` |
| `delay_us` avisaba recién en la llamada siguiente a la que veía vencido el plazo | `svc_delay.c` | Lo que se mira una vez por milisegundo llegaba 1 ms tarde |
| Una espera del Host DMA podía vencer si otra tarea ocupaba la CPU | `dev_dsp_host.c` | Ahora mira una vez más antes de abandonar |
| Toda lectura del DSP esperaba un `FIFOFULL` que no llega en el último bloque | `dev_dsp_host.c` | **No andaban el audio con el DSP ni `svc_ipc`**. Sólo se vio en el equipo |
| `SPISOMI` de la pantalla no estaba habilitado, y sin él no se avisa el fin de cada byte | `dev_lcd.c` | **El kernel se congelaba al iniciar la pantalla**. Sólo se vio en el equipo |
| El saludo al panel se mandaba una sola vez y se esperaba sin límite | `svc_panel.c` | Con un byte perdido no arrancaba. Ahora se repite cada 20 ms |

**Refresco de la SDRAM.** Con 32 MB, 4 bancos y 9 bits de columna hay 8192 filas,
no las 4096 con las que sale el valor de Korg. Con `0x7D6` se recorren todas en
128 ms, y lo habitual en estos chips es 64. [I] Ahora se usa `0x3E6`, calculado
para 8192. Refrescar de más nunca daña los datos y cuesta menos del 1 % del bus.

### Conocidos, sin tocar

- `wave2`: la grabación empieza en el índice 1 y no tiene límite; un morph negativo
  lee fuera de la tabla; el filtro está comentado.
- `polysynth` y `monosynth`: dividen varias veces por muestra; la suma de unísono
  satura antes de escalar.
- `attenuate`: es un ejemplo de perillas, no procesa por bloque.

## 10. Para confirmar en el equipo

El firmware de diagnóstico (`cpu/src/apps/diag`) mide casi todo lo de la lista:

```
make diag                  # compila, optimizado
make report PORT="puerto"  # lo manda por MIDI TRS y guarda build/report.txt
```

- Corre en RAM con hacktribe (rama `dev`). No escribe la flash: la lee para copiarla a la tarjeta.
- El resultado sale en la pantalla, por MIDI y en `DIAG.TXT` en la tarjeta. Las líneas con
  `!` son errores. Tarda unos 20 segundos, sin contar la copia de la flash la primera vez, y toca un tono de un segundo.
- Escribe un archivo de 4 MB en la tarjeta y después lo borra. Después lee los primeros 64 MB
  seis veces, a tres velocidades, sin escribir: cerca de 40 segundos más.
- Cualquier encoder mueve el texto. Al terminar queda como placa de sonido USB y anota los
  cambios de los pines desconocidos: sirve para sacar y poner la tarjeta, o mover su traba.
- `make -C test diag` lo corre entero en el emulador.

- El botón de encendido apaga el equipo.

**Ya medido** [M], el 29/12/2026, con 0 errores en el informe completo:

| Qué | Resultado |
| --- | --- |
| Reloj de la CPU | 299,9 MHz |
| DDR a 150 MHz, con bloques más grandes que la caché: leer, escribir, copiar | 129, 584 y 75 MB/s |
| RAM interna: leer, escribir, copiar | 270, 660 y 204 MB/s |
| Copia con EDMA | 124 MB/s |
| EMIFA que deja el cargador | 100 MHz, `CE2CFG = 0x00200101`, `AWCC = 0xF0000080` |
| DSP | CCLK 516,096 MHz, CLKIN 24,576 MHz |
| Mensajes por SPI1 | 0 perdidos de 200, respuesta en 72 µs |
| SDRAM del DSP | Sin errores al releerla 2 s después |
| Audio | 48.001,6 Hz según el reloj de la CPU, un tono de 1 s sin cortes |
| SD | `BSYDNE` llega; velocidades en la sección 5 |
| Leer los 16 MB de la flash y compararlos con la copia de la tarjeta | 15 s, 0 bytes distintos |

Lo que falta mirar:

1. Ciclos por bloque de un módulo real en el DSP: el diagnóstico usa uno vacío.
2. Función de GP8[15], GP6[6], GP6[11], GP7[11] y GP7[13].
3. Flash: ninguna escritura con nuestro driver. La instalación la hace el actualizador de Korg.
4. Audio USB: que lo reconozcan Linux, Windows y macOS, una hora sin cortes
   (`svc_usb_audio_status`), que al enviar un paquete con FIFO doble `TXPKTRDY` se libere
   enseguida, y desenchufar mientras suena.
5. Si hacen falta los 2 s de espera al arrancar (`svc_system.c`), casi todo el
   tiempo de inicio.

## 11. Manuales

En `reference/`, con sus direcciones de origen en `reference/README.md`:

| Archivo | Contenido |
| --- | --- |
| `am1802.pdf` | AM1802, hoja de datos |
| `spruh84c.pdf` | AM1802, manual técnico. EDMA3 cap. 14, MMC/SD cap. 20, USB cap. 25 |
| `spraba5d.pdf` | Cargador de arranque del AM18xx (ROM y AIS) |
| `ADSP-BF522_…_BF527.pdf` | BF523, hoja de datos |
| `ADSP-BF52x_hwr_rev1.2.pdf` | BF52x, manual de hardware. DMA cap. 6, SDRAM cap. 7, Host DMA cap. 8, SPI cap. 22 |
| `Blackfin_pgr_rev2.2.pdf` | Instrucciones del Blackfin |
| `EE-240_Rev4.pdf` | Formato de arranque del Blackfin |
