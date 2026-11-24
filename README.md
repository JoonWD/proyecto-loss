# FPSvideo

Aplicación experimental para explorar el escalado y procesamiento de video. En
esta etapa permite seleccionar un video local y consultar su duración,
resolución y FPS cuando el sistema puede leer esos metadatos. Todavía no captura
pantallas, procesa video ni genera cuadros intermedios.
Si el sistema no proporciona todos los datos, FPSvideo usa FFprobe como
alternativa.
La lectura completa de algunos archivos MKV sigue pendiente; en la prueba
actual no se obtuvieron resolución ni FPS.

## Desarrollo en Windows

Requisitos:

- Flutter SDK en el canal estable.
- Git para Windows.
- Visual Studio Build Tools 2022 con la carga de trabajo **Desarrollo para el
  escritorio con C++**.

Desde la carpeta del proyecto:

```powershell
flutter doctor
flutter pub get
flutter run -d windows
```

Para validar cambios y generar una versión de prueba:

```powershell
flutter analyze
flutter test
flutter build windows --release
```

## Otras plataformas

El proyecto tiene carpetas iniciales para macOS y Android. Para compilar para
macOS se necesita macOS con Xcode; para Android se necesita Android Studio y el
Android SDK. Por ahora el entorno está preparado y verificado para Windows.

La primera compilación de Windows descarga las bibliotecas precompiladas de
FFmpeg. El paquete FFmpegKit Minimal está bajo LGPL-3.0. Al distribuir la
aplicación, conserva junto al ejecutable la carpeta
`licenses/ffmpeg_kit_flutter_new_min/` generada por el paquete, que contiene los
avisos de licencia de FFmpeg y sus bibliotecas.
