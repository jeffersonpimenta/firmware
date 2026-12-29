@echo off
rem Uso: iniciar.cmd IP-DESTE-PC CLIENTE     ex.: iniciar.cmd 192.168.0.10 sitio
"%ProgramFiles%\Git\bin\bash.exe" "%~dp0iniciar.sh" %*
