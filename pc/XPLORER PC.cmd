@echo off
rem XPLORER + - (c) 2026 cedsaill
rem XPLORER PC : ouvre l'acces aux disques de ce PC pour ta console (XPLORER +), dans cette
rem seule fenetre. Fermer la fenetre coupe tout acces.
title XPLORER PC
mode con: cols=110 lines=40 >nul 2>&1
powershell -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0xplorer-pc.ps1"
if errorlevel 1 (
  echo.
  echo   XPLORER PC s'est arrete. Appuie sur une touche pour fermer.
  pause >nul
)
