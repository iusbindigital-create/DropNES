# DropNES

![Language](https://img.shields.io/badge/Language-C-blue)
![Platform](https://img.shields.io/badge/Platform-Windows%20(Win32)-0078D6)
![Dependencies](https://img.shields.io/badge/Dependencies-None-brightgreen)
![License](https://img.shields.io/badge/License-MIT-yellow)

**DropNES** es un emulador de **Nintendo Entertainment System (NES)** ligero, escrito desde cero en un único archivo de **C puro** usando exclusivamente la **Win32 API** (sin SDL2, Raylib ni librerías externas).

Su función distintiva es el **parcheo temporal `.ips` en memoria mediante Drag & Drop**: puedes arrastrar un archivo `.ips` directamente sobre la ventana del emulador para probar *ROM hacks* al instante sin modificar jamás tu archivo `.nes` original en disco.

---

## Características principales

- **Parcheo `.ips` volátil (Soft-Patching en RAM):** arrastra un parche `.ips` a la ventana para aplicarlo en vivo sobre una copia en memoria. Presiona `R` en cualquier momento para descartarlo y volver instantáneamente a la ROM original.
- **Drag & Drop directo:** también puedes arrastrar archivos `.nes` sobre la ventana para cambiar de juego sobre la marcha.
- **CPU 6502 (Ricoh 2A03):** implementación completa de los 151 *opcodes* oficiales, manejo de pila, OAM DMA (`$4014`), `NMI` e `IRQ`.
- **PPU por *scanlines*:** paleta maestra NTSC de 64 colores, fondos con *scroll*, sprites `8x8` y `8x16`, prioridades, *mirroring* dinámico y detección de *Sprite 0 Hit*.
- **APU (Audio):** emulación de los 4 canales clásicos (**Pulse 1**, **Pulse 2**, **Triangle** y **Noise**) con salida nativa a 44.1 kHz vía Win32 `waveOut`.
- **Mappers soportados:**
  - **Mapper 0 (NROM):** *Super Mario Bros.*, *Donkey Kong*, *Excitebike*, etc.
  - **Mapper 1 (MMC1):** *The Legend of Zelda*, *Metroid*, *Mega Man 2*, etc.
  - **Mapper 2 (UxROM):** *Castlevania*, *Contra*, *Mega Man*, etc.
  - **Mapper 3 (CNROM):** *Arkanoid*, *Adventure Island*, etc.
  - **Mapper 4 (MMC3):** *Super Mario Bros. 3*, *Kirby's Adventure*, *Mega Man 3–6*, etc. (con contador de `IRQ` por *scanline*).
- **Savestates rápidos:** guarda y carga el estado completo de la consola (CPU, PPU, APU, Mapper, RAM, PRG-RAM y CHR-RAM) en archivos `.nst`.
- **Interfaz nativa y ligera:** selector de archivos automático al abrir con doble clic, sincronización NTSC precisa (~60.1 FPS), contador de FPS en la barra de título y notificaciones en pantalla (OSD).

---

## Controles

| Botón NES / Acción | Tecla |
| :--- | :--- |
| Cruceta (D-Pad) | Flechas (`↑` `↓` `←` `→`) |
| Botón **A** (Saltar) | `X` |
| Botón **B** (Correr / Disparar) | `Z` |
| **Start** | `Enter` |
| **Select** | `Shift` |
| Guardar estado (*Savestate*) | `F5` |
| Cargar estado (*Savestate*) | `F7` |
| Revertir parche `.ips` temporal | `R` |
| Pausar / Reanudar emulación | `P` |
| Ejecutar paso a paso (Debug CPU) | `S` |
| Salir | `ESC` |

---

## Uso

1. Descarga `DropNES.exe` desde la sección de **Releases** (o compílalo siguiendo los pasos de abajo).
2. Haz doble clic en `DropNES.exe` para abrir el selector de archivos y elegir una ROM `.nes`, o ejecútalo desde la consola:

```bash
DropNES.exe ruta/a/tu_juego.nes
```

3. Mientras juegas, arrastra y suelta un parche `.ips` compatible sobre la ventana para parchear la ROM temporalmente en RAM.
4. Presiona `R` si deseas quitar el parche y reiniciar la ROM original sin modificaciones.

---

## Compilación (Windows + MinGW)

Solo necesitas **GCC (MinGW)** instalado en Windows. No se requiere instalar ninguna biblioteca externa:

```bash
gcc -Wall -Wextra -O2 main.c -o DropNES.exe -lgdi32 -lshell32 -lwinmm -lcomdlg32 -mwindows
```

> **Nota para depuración:** Si quieres ver la consola de texto para inspeccionar el trazado paso a paso de la CPU (tecla `S`), compila omitiendo la bandera `-mwindows` al final.

---

## Aviso legal

Este repositorio contiene únicamente el código fuente de **DropNES**. **No incluye ni distribuye archivos ROM (`.nes`), BIOS ni parches con derechos de autor.** El usuario es responsable de proporcionar sus propias copias legales o juegos *homebrew*.

---

## Licencia

Este proyecto se distribuye bajo la licencia **MIT**. Consulta el archivo `LICENSE` para más detalles.