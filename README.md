# KYC-Capture-Integrity-Research
### Exploiting and Defending AI Blind Spots in KYC Systems
**Author:** Reda Oujane
**Context:** Hands-On Testing 2026 (Dec 3-4, 2026, Mexico City / Virtual)

---

## ⚠️ Disclaimer & Ethical Use 

This project is a **local, opt-in research prototype** created strictly for **educational and defensive security research purposes**. 

**This tool is NOT intended for any unauthorized, illegal, or malicious use.** 

*   **No Real Systems Targeted:** The DLL injection and hooking techniques demonstrated here are designed to interact *only* with the provided synthetic test target (`CameraTestTarget.exe`). 
*   **No Firmware Modification:** This project does not modify camera firmware or any real-world device hardware.
*   **Purpose:** The goal is to understand and demonstrate the **trust boundary** between a client-reported device context (e.g., a desktop browser emulating a mobile view) and server-side verification in KYC (Know Your Customer) pipelines. It illustrates why a "high document-image score" does not equal a "trustworthy capture."
*   **Responsibility:** The author assumes no liability for any misuse of the concepts or code provided. Users are solely responsible for complying with all applicable laws and regulations.

---

## 📖 About the Project & Conference Context

This repository contains the supporting code and materials for the talk **"Breaking the Bouncer: Exploiting and Defending AI Blind Spots in KYC Systems"** presented at **Hands-On Testing 2026**.

### Conference Overview
**Hands-On Testing 2026** (December 3-4, 2026) was a global virtual conference focused on modern software quality and AI-driven engineering. The speaker lineup included experts from Europe, India, the USA, and Africa, covering topics such as testing LLM responses, KYC security, AI-assisted testing, and production resilience[reference:0]. 

### Talk Summary: "Breaking the Bouncer"
The presentation addressed a critical gap in KYC security: **A KYC pass is a decision, not proof of truth.** It only shows that the system accepted the evidence it received under its specific checks.

**Key Discussion Points:**
1.  **Confidence Scores Have a Scope:** A high document-image score does not prove the image came from a trusted camera or that a physical document was present.
2.  **The Missing Layer:** Most KYC systems heavily check the **document** and the **selfie** but treat the **capture source** as a separate, often overlooked question.
3.  **The Research Demo (PoC):** A controlled test was shown where a desktop browser (emulating a mobile view) was used to feed a system an image that was accepted, highlighting a potential blind spot in *capture provenance*.
4.  **Defense in Layers:** The talk argued that no single score should carry the whole decision. Robust KYC requires checking **document evidence**, **capture provenance**, **device/app integrity**, and having a **fair decision/review process**.

---

## 📂 Repository Structure

This repository is divided into two main parts: the **Presentation** and the **Technical Proof-of-Concept (PoC)**.

### 1. Presentation (`presentation_choladeck.pptx`)
The full slide deck from the conference talk, covering the theoretical framework, the trust boundary diagram, and the layered defense model.

### 2. Technical Proof-of-Concept (`windows-x64-c-minhook-usb-logitech/`)
This is a local test harness demonstrating the concept of **capture path manipulation** in a controlled environment.

**What it does:**
*   Loads `HookCamera.dll` into the supplied `CameraTestTarget.exe`.
*   Hooks the test program's exported `FrameSource_Read` function using **MinHook**.
*   Applies live RGB24 offsets (X, Y, Scale) to the frames, simulating how a capture path can be altered before the server receives the data.
*   Includes a **Dashboard** for live calibration and a **CameraCapture** module for direct Media Foundation camera processing.

**How to Build & Run (Summary):**
1.  Build using CMake (Visual Studio 2022, x64). CMake fetches MinHook automatically.
2.  Start `CameraTestTarget.exe`.
3.  Inject the DLL using `Injector.exe <PID> <DLL_PATH>`.
4.  Adjust settings live using `CalibrationControl.exe` or `CalibrationDashboard.exe`.
![Proof of Injection](images/proof_of_injection.jpg)
![Successful Injection](images/real_camera_succes_injection_web.jpg)
*(For full build instructions, refer to the detailed README in the source folder.)*

---

## 🔗 Connect & References

*   **Author:** Reda Oujane
*   **Conference:** [Hands-On Testing 2026](https://handsontesting.com/)
*   **Technical References:** 
    *   [Media Foundation: Enumerating Capture Devices](https://learn.microsoft.com/en-us/windows/win32/medfound/audio-video-capture)
    *   [Media Foundation: Processing Data with Source Reader](https://learn.microsoft.com/en-us/windows/win32/medfound/processing-media-data-with-the-source-reader)

---
*Trust is built in layers. Check the base, not just the picture.*