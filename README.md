# Tetris - Purdue Proton

This project implements a Tetris variant with several gamemodes on the Raspberry Pi 2350B, also found on the Raspberry Pi Pico 2.

This project was created in 2025 with minimal LLM input. LLM assisted areas included the display driver in PIO and T-Spin detection logic. Since Dec 2026, major changes have been made to the project using agentic coding. All art assets, including fonts, were drawn by hand.


## Overview

Tetris runs on a 64×64 RGB LED matrix and supports head-to-head multiplayer using UART communication between two Proton boards.
  
Gameplay uses an NES controller for input, includes custom audio playback over PWM, and features a full UI rendered with a custom bitmap font.

## Screenshots

| Title screen | Multiplayer gameplay |
|:---:|:---:|
| ![Title screen with singleplayer selected](art/example/title%20screen%20example.png) | ![Multiplayer gameplay with incoming garbage](art/example/multiplayer%20gameplay%20example.png) |

## Core Features

- **LED Matrix Graphics**  
  Rendering to a 64×64 Adafruit matrix using PIO and two framebuffers, with the refresh run entirely in PIO and DMA. 10-bit color with adjustable bit depth, brightness and refresh rate. Display driver written from scratch, art drawn by hand.

- **NES Controller Input**  
  GPIO-based polling and detection of an original NES controller.

- **Game Modes**  
  Six singleplayer modes (classic, blitz, sprint, zen, survival and cheese race) and three multiplayer modes (battle, blitz race and sprint race).

- **Multiplayer Support**  
  Board-to-board communication over UART via a USB-A cable for real-time competitive gameplay, using CRC-checked packets.

- **Leaderboards**  
  High scores for each mode, saved to flash and kept in sync between both consoles, with an admin panel for managing entries.

- **Audio System**  
  PWM-based playback of music and sound effects through a filtered line-level output, with double-buffered DMA streaming.

## Team Roles

- **Andrei** – game logic, graphics, art, music, display driver, input driver, multiplayer hardware and software
- **Raahil** – display hardware
- **Amy** – audio hardware and driver
- **Davis** – input hardware

## References

- [Tetris Wiki: Guidelines Overview](https://tetris.wiki/Tetris_Guideline)
- [2009 Tetris internal design guidelines](https://dn720004.ca.archive.org/0/items/2009-tetris-variant-concepts_202201/2009%20Tetris%20Design%20Guideline.pdf)
