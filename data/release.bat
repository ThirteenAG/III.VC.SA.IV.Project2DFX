call EmbedPDB.bat

powershell -NoProfile -ExecutionPolicy Bypass -File "Sign.ps1" ^
    -SearchPaths ".\*.asi" ^
    -MaxParallel 8

if %errorlevel% neq 0 (
    echo ERROR: Signing failed!
    exit /b 1
)

7za a -tzip ".\2DFXDataGrabber.zip" ".\2DFXDataGrabber\*"   -x!*.pdb -x!*.db -x!*.ipdb -x!*.iobj -x!*.lib -x!*.exp -x!.gitkeep

7za x -p1 2DFXDataGrabber\iv_data.7z -o2DFXDataGrabber -y
copy /b/v/y "2DFXDataGrabber\2DFXDataGrabber.exe" "2DFXDataGrabber\iv_data\2DFXDataGrabber.exe"
cd 2DFXDataGrabber
cd iv_data
.\2DFXDataGrabber.exe
if errorlevel 1 exit /b 1
cd ..
cd ..
copy /b/v/y "2DFXDataGrabber\iv_data\IVLodLights.dat" "IVLodLights\IVLodLights.dat"

7za x -p1 2DFXDataGrabber\sa_data.7z -o2DFXDataGrabber -y
copy /b/v/y "2DFXDataGrabber\2DFXDataGrabber.exe" "2DFXDataGrabber\sa_data\2DFXDataGrabber.exe"
cd 2DFXDataGrabber
cd sa_data
.\2DFXDataGrabber.exe --baseline "..\..\SALodLights\SALodLights.dat" --keep-pools
if errorlevel 1 exit /b 1
cd ..
cd ..
copy /b/v/y "2DFXDataGrabber\sa_data\SALodLights.dat" "SALodLights\SALodLights.dat"

7za x -p1 2DFXDataGrabber\vc_data.7z -o2DFXDataGrabber -y
copy /b/v/y "2DFXDataGrabber\2DFXDataGrabber.exe" "2DFXDataGrabber\vc_data\2DFXDataGrabber.exe"
cd 2DFXDataGrabber
cd vc_data
.\2DFXDataGrabber.exe --baseline "..\..\VCLodLights\VCLodLights.dat" --keep-pools
if errorlevel 1 exit /b 1
cd ..
cd ..
copy /b/v/y "2DFXDataGrabber\vc_data\VCLodLights.dat" "VCLodLights\VCLodLights.dat"

7za x -p1 2DFXDataGrabber\iii_data.7z -o2DFXDataGrabber -y
copy /b/v/y "2DFXDataGrabber\2DFXDataGrabber.exe" "2DFXDataGrabber\iii_data\2DFXDataGrabber.exe"
cd 2DFXDataGrabber
cd iii_data
.\2DFXDataGrabber.exe --baseline "..\..\IIILodLights\IIILodLights.dat" --keep-pools
if errorlevel 1 exit /b 1
cd ..
cd ..
copy /b/v/y "2DFXDataGrabber\iii_data\IIILodLights.dat" "IIILodLights\IIILodLights.dat"

7za a -tzip ".\III.Project2DFX.zip" ".\IIILodLights\*"      -x!*.pdb -x!*.db -x!*.ipdb -x!*.iobj -x!*.lib -x!*.exp -x!.gitkeep -xr!*.cfg
7za a -tzip ".\VC.Project2DFX.zip"  ".\VCLodLights\*"       -x!*.pdb -x!*.db -x!*.ipdb -x!*.iobj -x!*.lib -x!*.exp -x!.gitkeep -xr!*.cfg
7za a -tzip ".\SA.Project2DFX.zip"  ".\SALodLights\*"       -x!*.pdb -x!*.db -x!*.ipdb -x!*.iobj -x!*.lib -x!*.exp -x!.gitkeep -xr!*.cfg
7za a -tzip ".\IV.Project2DFX.zip"  ".\IVLodLights\*"       -x!*.pdb -x!*.db -x!*.ipdb -x!*.iobj -x!*.lib -x!*.exp -x!.gitkeep -xr!*.cfg
7za a -tzip ".\Mafia.Project2DFX.zip" ".\MafiaLodLights\*" -x!*.pdb -x!*.db -x!*.ipdb -x!*.iobj -x!*.lib -x!*.exp -x!.gitkeep -xr!*.cfg
rem The settings file is written by the plugin on its first start (and by FusionFixHub or the site): never in the
rem package, where an update would overwrite the player's settings. The old ini isn't read any more.
for %%z in (III VC SA IV Mafia) do (
    7za l "%%z.Project2DFX.zip" | findstr /i /r "LodLights\.cfg LodLights\.ini" && (echo ERROR: %%z.Project2DFX.zip contains a settings file & exit /b 1)
)
rem the console plugins, laid out the way they are unpacked into the folder of the emulator
7za a -tzip ".\GTAVCS.PCSX2F.Project2DFX.zip" ".\GTAVCS.PCSX2F.Project2DFX\*" -xr!*.objects -xr!*.map -xr!.gitkeep
7za a -tzip ".\GTALCS.PCSX2F.Project2DFX.zip" ".\GTALCS.PCSX2F.Project2DFX\*" -xr!*.objects -xr!*.map -xr!.gitkeep
7za a -tzip ".\GTAVCS.PPSSPP.Project2DFX.zip" ".\GTAVCS.PPSSPP.Project2DFX\*" -xr!*.objects -xr!*.map -xr!*.elf -xr!.gitkeep
7za a -tzip ".\GTALCS.PPSSPP.Project2DFX.zip" ".\GTALCS.PPSSPP.Project2DFX\*" -xr!*.objects -xr!*.map -xr!*.elf -xr!.gitkeep
EXIT

7-Zip Extra
~~~~~~~~~~~
License for use and distribution
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Copyright (C) 1999-2016 Igor Pavlov.

7-Zip Extra files are under the GNU LGPL license.


Notes: 
  You can use 7-Zip Extra on any computer, including a computer in a commercial 
  organization. You don't need to register or pay for 7-Zip.


GNU LGPL information
--------------------

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation; either
  version 2.1 of the License, or (at your option) any later version.

  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You can receive a copy of the GNU Lesser General Public License from 
  http://www.gnu.org/

