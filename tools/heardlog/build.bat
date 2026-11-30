@echo off
rem Sestavi HeardLog.exe kompilatorem C#, ktery je soucasti Windows (.NET Framework 4.x). Nic se neinstaluje.
cd /d "%~dp0"
set CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe
if not exist "%CSC%" set CSC=%WINDIR%\Microsoft.NET\Framework\v4.0.30319\csc.exe
"%CSC%" /nologo /target:winexe /optimize+ /out:HeardLog.exe /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Net.dll HeardLogApp.cs CryptoPanel.cs DataPanel.cs OsmMap.cs
if errorlevel 1 (echo Sestaveni se nepovedlo & pause & exit /b 1)
echo Hotovo: HeardLog.exe
