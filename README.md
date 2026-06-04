# MediScan

A real-time medication label reader for the elderly and anyone who has difficulty reading prescription bottles. Point your camera at any pill bottle — MediScan OCRs the label, pulls verified drug information from the FDA database, and reads the name, dosage, warnings, and expiration status aloud.

---

## How it works

1. Point your camera at a medication label
2. Press **Scan Label**
3. MediScan reads the label, looks up the drug on OpenFDA, and speaks a plain-English summary aloud
4. The result cards show dosage instructions, warnings, and whether the medication is expired

---

## Features

- **Real-time OCR** — Tesseract reads the label text from your camera feed
- **FDA drug lookup** — cross-references the scanned drug name against the OpenFDA database for verified dosage, indications, and warnings
- **Text-to-speech** — reads the full summary aloud with word-by-word highlighting
- **Expiry detection** — flags expired medications in red
- **Scan history** — tracks every drug scanned in the current session
- **Glassy dark UI** — clean black/white/red interface

---

## Tech stack

| Layer | Technology |
|---|---|
| Backend | C (POSIX sockets, pthreads) |
| Camera | ffmpeg `libavdevice` (AVFoundation on macOS) |
| OCR | Tesseract C API + leptonica |
| Drug lookup | libcurl → OpenFDA REST API |
| JSON | cJSON (bundled) |
| WebSocket | Hand-rolled RFC 6455 over POSIX sockets |
| TTS | macOS `say` via `popen()` |
| Frontend | Vanilla JavaScript + CSS |

No Python. No frameworks. No external runtime dependencies beyond what Homebrew provides.

---

## Dependencies

```bash
brew install ffmpeg tesseract
```

`libcurl` is provided by the macOS SDK. `cJSON` is bundled in `src/vendor/`.

---

## Build & run

```bash
make
./mediscan
```

Then open **http://localhost:5001** in your browser.

The first launch will prompt for camera access. Grant it and the feed will appear within a few seconds.

---

## Project structure

```
mediscan/
├── Makefile
├── src/
│   ├── main.c          # entry point + OCR worker thread
│   ├── server.c        # HTTP + WebSocket server (POSIX sockets)
│   ├── camera.c        # camera capture thread (AVFoundation via ffmpeg)
│   ├── ocr.c           # Tesseract OCR + leptonica preprocessing
│   ├── drug_parser.c   # regex extraction of name, dosage, expiry, warnings
│   ├── drug_lookup.c   # OpenFDA API client (libcurl + cJSON)
│   ├── tts.c           # text-to-speech + word timing
│   ├── state.c         # shared state + WebSocket broadcast
│   └── vendor/cJSON    # bundled JSON library
└── static/
    ├── index.html
    ├── app.js
    └── styles.css
```
