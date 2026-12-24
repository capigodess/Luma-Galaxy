# Luma Galaxy para Android (teléfono y tablet)

Port táctil del mismo código del juego que la versión de Windows, en una
 carpeta aparte (`android/`): la versión de Windows no cambia.

## Qué es

- `libgame.so`: el juego y el renderizador vgx (OpenGL ES 3 / GLES sobre el
  driver del dispositivo), el mismo código que en Windows.
- `libmain.so`: un lanzador mínimo (`NativeActivity`) que reserva la ventana
  de direcciones de 32 bits del juego y carga `libgame.so` en `0x98000000`.
- `libreserve.so`: se precarga con `wrap.sh` para reservar esa ventana antes
  de que Android coloque sus heaps.
- Los controles táctiles usan los PNG de botones del jugador (A, B, C, Z,
  start, salto-giro, cruceta y joystick), convertidos a texturas al compilar.
- El icono de la aplicación sale de `icon.png` (en la raíz del repositorio):
  al compilar se generan las versiones mdpi…xxxhdpi.

## Compilar

Requiere el JDK 17, el SDK de Android (platform 34, build-tools 34.0.0) y el
NDK 27.2. Por defecto se buscan en `C:\Users\Personal\Android`; se puede
cambiar con la variable `LUMA_ANDROID_DIR`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-android.ps1
```

El APK sale en `android\build\LumaGalaxy-android.apk`.

## Instalar los datos del juego

El APK no incluye datos de Nintendo. La propia app los instala en el teléfono,
sin necesidad de un PC: al abrirla sin datos aparece el **instalador**, que pide
tu copia de Super Mario Galaxy en formato **ISO**, la lee con su propio lector
de discos de Wii, extrae los archivos y los convierte con el mismo conversor de
la versión de Windows (Python va incluido en el APK).

- Todo queda en `/storage/emulated/0/LumaGalaxy` (`game`, `saves`, `logs`), una
  carpeta visible desde el explorador de archivos y que la versión de Windows
  también puede usar copiándola a `build\`.
- Hacen falta unos 10 GB libres; la imagen extraída se borra al terminar.
- La primera vez Android pide el permiso «Acceso a todos los archivos» para
  poder escribir en esa carpeta. Si lo niegas, la app puede usar su
  almacenamiento privado, pero entonces la carpeta no será visible.
- Los formatos comprimidos (RVZ, WIA, GCZ, CISO) y WBFS todavía se extraen con
  la versión de Windows; el instalador del teléfono pide una ISO.

También puedes copiar los datos ya convertidos a mano:

```powershell
adb push build\game  /sdcard/LumaGalaxy/game
adb push build\saves /sdcard/LumaGalaxy/saves
```

La app espera:

```
/sdcard/LumaGalaxy/game/sys/fst.bin      (y el resto de sys/)
/sdcard/LumaGalaxy/game/files/...        (textos, escenarios, películas)
/sdcard/LumaGalaxy/saves/                (partidas; se crea sola)
/sdcard/LumaGalaxy/options.ini           (ajustes; se crea sola)
```

## Instalar el APK

```powershell
adb install -r android\build\LumaGalaxy-android.apk
adb shell monkey -p com.lumagalaxy.port 1
```

El APK es `debuggable` y lleva `wrap.sh` a propósito: Android solo ejecuta
`wrap.sh` en apps depurables con las librerías nativas extraídas.

## Controles

- **Joystick izquierdo**: mover a Mario (stick del Nunchuk, y la inclinación en
  los niveles que se controlan inclinando).
- **Cruceta**: direcciones del mando (menús).
- **A**: saltar / confirmar.
- **B**: agacharse / volver.
- **C**: abrir Opciones en el menú de pausa.
- **Z**: agacharse (Z del Nunchuk).
- **Estrella (salto-giro)**: girar.
- **+ (start)**: pausa.
- **Tocar la imagen**: apunta el puntero del mando; un toque hace clic (y un
  pulso corto de A para los menús). Arrastrar mueve el puntero.

Los ajustes de imagen y del juego (resolución interna, antialiasing, idioma,
volúmenes) están en Opciones dentro del menú de pausa, igual que en Windows.
En el menú de pausa, los dos iconos de arriba a la izquierda abren **Opciones**
y **Logros**; también se pueden elegir con A sobre ellos.

### Pantalla ancha (Hor+)

En pantallas más anchas que 16:9 (como las 20:9 de los teléfonos) la opción
**Pantalla ancha (Hor+)** de Opciones (activada por defecto, `wide_aspect` en
`options.ini`) amplía el campo de visión horizontal en lugar de estirar la
imagen. Se aplica al momento y cubre la cámara 3D, el HUD, los layouts 2D y los
fondos 3D que estaban pensados para 16:9, incluido el cielo de la pantalla de
selección de estrella que aparece al llegar a una galaxia. Al desactivarla se
vuelve al encuadre 16:9 original.

### Overlay táctil

Opciones incluye además, solo en Android, una entrada **Overlay táctil** que abre
un editor a tamaño real: el overlay se dibuja encima de la página tal como se ve
en el juego y cada control se puede arrastrar directamente con el dedo para
colocarlo donde se quiera, con límites para que no salga de la pantalla. En el
centro quedan las filas de ajustes y la descripción de la fila seleccionada. Se
maneja con Arriba/Abajo (elegir fila), Izquierda/Derecha, A o tocando las
flechas de cada fila (cambiar valor) y B, Volver o el botón de atrás para salir.

- **Opacidad** (`touch_opacity`): transparencia de los botones, 10 %–100 %
  (60 % por defecto).
- **Tamaño general** (`touch_scale`): escala de todos los controles, 50 %–150 %.
- **Posición X** / **Posición Y** (`touch_pos_x`, `touch_pos_y`): desplazamiento
  de todos los controles, −25 %–+25 % del lado corto de la pantalla.
- **Tamaño del joystick**, **de la cruceta**, **de botones** y **de Start**
  (`touch_joy_size`, `touch_dpad_size`, `touch_button_size`, `touch_start_size`):
  tamaño de cada grupo por separado, 60 %–150 %.
- **Separación entre botones** (`touch_button_gap`): distancia entre A, B, C, Z y
  Spin, 60 %–150 %.
- **Recorrido del stick** (`touch_stick_travel`): cuánto se mueve la palanca al
  inclinarla, 25 %–100 %.
- **Bloque izquierdo X/Y** (`touch_left_x`, `touch_left_y`) y **Bloque derecho
  X/Y** (`touch_right_x`, `touch_right_y`): desplazamiento independiente del
  stick + cruceta y de los botones + Start, −25 %–+25 %.
- **Arrastrar cada control**: al mover un control con el dedo se guarda su
  desplazamiento propio (`touch_joy_x/y`, `touch_dpad_x/y`, `touch_a_x/y`,
  `touch_b_x/y`, `touch_c_x/y`, `touch_z_x/y`, `touch_spin_x/y`,
  `touch_start_x/y`), −200 %–+200 % del lado corto de la pantalla.
- **Volver a predeterminado**: restablece de una vez todos los ajustes del
  overlay (incluidos los desplazamientos individuales) a sus valores iniciales.

Todos los controles se recolocan alrededor de las esquinas y se limitan al área
visible para que ninguno pueda quedar fuera de la pantalla. Por defecto se
colocan con una disposición parecida a la de Dolphin: el joystick abajo a la
izquierda, la cruceta a su lado, Z arriba a la derecha con B debajo, A abajo a
la derecha, C a la izquierda de A, Start (+) encima de C y el giro entre Start y
B. Mientras la página
Overlay táctil está abierta, el overlay real se muestra a tamaño completo sin
estados de pulsación y los toques sobre sus controles los arrastran; el resto de
toques se usan para manejar las filas y flechas de la página. Los valores se
guardan en `/sdcard/LumaGalaxy/options.ini` y se aplican al momento; los toques
se detectan en la misma posición en la que se dibujan los controles.
