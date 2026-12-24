# Luma Galaxy

Port propio de **Super Mario Galaxy** para Windows y Android, construido sobre
una decompilación del juego. El proyecto no incluye ni distribuye datos de
Nintendo: el jugador aporta su propia imagen del disco y el instalador la
convierte en el formato que usa el port.

## Estado

- **PC (Windows)**: render OpenGL/GLES3 a través de ANGLE sobre Direct3D 11.
  Ventana de 1152x660, sin Vulkan.
- **Android**: paquete `com.lumagalaxy.port`, `NativeActivity`, Android 8.0
  (API 26) o superior, orientación horizontal. El APK incluye el conversor
  (Python embebido) para instalar el juego desde la ISO del propio teléfono.
  Incluye overlay táctil configurable (tamaño, opacidad, posición y geometría de
  cada grupo de controles), con editor a tamaño real para arrastrar los controles
  y opción de volver a predeterminados, en Opciones.
- **Logros**: 50 logros propios del port, con notificaciones y un panel de Logros
  accesible desde el menú de pausa (junto al icono de Opciones), guardados en
  `achievements.json` dentro de la carpeta de partidas.
- **Pantalla ancha (Hor+)**: en pantallas más anchas que 16:9 (por ejemplo 20:9)
  amplía el campo de visión horizontal sin estirar la imagen. Se activa o
  desactiva en Opciones (**Pantalla ancha (Hor+)**) y se guarda como
  `wide_aspect` en `options.ini` (activado por defecto). Cubre cámara, HUD,
  layouts, pantallas de selección de estrella y los fondos 3D correspondientes.

## Estructura

```
source/            Código del port de PC y de la capa de plataforma compartida
  decomp/          Código decompilado del juego
  platform/        Capa de plataforma (GX/GLES, audio, entrada, ajustes...)
  third_party/     ANGLE y SDL2
  windows/         Arranque y ventana de Windows
android/           Proyecto Android (Java + código nativo + recursos)
tools/             Scripts de compilación y conversión de datos
```

## Compilar en Windows

Requisitos: Visual Studio 2022 (herramientas C++), LLVM/Clang, CMake y Ninja.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1
```

El resultado queda en `build\LumaGalaxy.exe`. En el primer arranque el
instalador pide la imagen del disco del juego.

## Compilar en Android

Requisitos: JDK 17, Android SDK 34 y NDK 27.2.12479018 (por defecto en
`C:\Users\Personal\Android`; se puede cambiar con `-Toolchain` o la variable
`LUMA_ANDROID_DIR`).

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-android.ps1
```

El APK se genera en `android\build\LumaGalaxy-android.apk`.

## Aviso legal

Este proyecto no está afiliado a Nintendo. No se incluyen ROMs, imágenes de
disco, modelos, texturas, sonidos ni ningún otro recurso propiedad de Nintendo.
Para usarlo necesitas una copia legal del juego.
