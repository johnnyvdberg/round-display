@echo off
rem Fool-proof flasher for both chips of the knob (Windows). Usage: flash [identify|build <dir>|image <s3|esp32> <file>|backup <chip>]
setlocal
cd /d "%~dp0flasher"
where node >nul 2>nul || (echo Node.js 18 or newer is required: https://nodejs.org & exit /b 1)
if not exist node_modules (
  call npm install --no-audit --no-fund || echo (npm install failed: continuing with the plain text UI)
)
node bin\knob-flash.mjs %*
