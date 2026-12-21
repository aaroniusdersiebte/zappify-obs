# zappify-obs – OBS-Plugin „Zappify Sources“
Eigenes, öffentliches GPL-Repo. Gegenstelle: `C:\Streaming\Code\visual` (`src/main/services/obsSources/`). Nie Zappify-Code hierher oder OBS-/GPL-Code nach Zappify kopieren.

- Bauen aus WSL: `cmd.exe /c build.cmd` (CMake findet VS dort nicht). `.deps` ist eine Junction auf `..\obs\.deps` (ZoomSync) – Inhalt nie löschen.
- Ausliefern: `version` in `buildspec.json` erhöhen, bauen, `dist/zappify-sources` nach `visual/engine/obs-plugin/` kopieren und dort committen; hier denselben Stand committen + pushen (GPL: Quellcode zur ausgelieferten DLL).
- Protokolländerung = `src/layer-hub.cpp` UND `ObsLayerBridge.js`; inkompatibel → Protokollnummer in beiden erhöhen.
- Portables OBS lädt nur aus `obs-plugins\64bit` + `data\obs-plugins\<name>`, nicht aus `plugins\`.
- Testen nur in einer eigenen portablen OBS-Kopie (`--portable --multi`), nie im OBS des Nutzers.
