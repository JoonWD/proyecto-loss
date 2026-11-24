# FPSvideo

Aplicación experimental para explorar el escalado y procesamiento de video. El
proyecto está en una etapa inicial: permite seleccionar un video local, pero
todavía no captura pantallas, procesa video ni genera cuadros intermedios.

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
