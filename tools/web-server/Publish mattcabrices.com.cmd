@echo off
title Publish mattcabrices.com
echo Publishing C:\AU8000\tools\web-server\site to the TV...
echo.
python "%~dp0publish_site.py"
echo.
if errorlevel 1 (echo Something went wrong - see above.) else (echo Done!)
pause
