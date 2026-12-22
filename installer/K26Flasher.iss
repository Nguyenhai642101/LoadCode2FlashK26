; Inno Setup script for K26 SOM QSPI Flasher (Standalone Windows Installer)
#ifndef RepoRoot
  #define RepoRoot ".."
#endif
#ifndef StageDir
  #define StageDir "..\staging\K26Flasher"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif

[Setup]
AppId={{B48D9A2F-4F1D-4E53-9A40-4B3236464C53}
AppName=K26 SOM QSPI Flasher
AppVersion=1.0.0
AppVerName=K26 SOM QSPI Flasher 1.0.0
AppPublisher=K26Flasher
DefaultDirName={autopf}\K26 SOM QSPI Flasher
DefaultGroupName=K26 SOM QSPI Flasher
AllowNoIcons=yes
OutputDir={#OutputDir}
OutputBaseFilename=K26Flasher-Setup-1.0.0
SetupIconFile={#RepoRoot}\src\resources\app.ico
UninstallDisplayIcon={app}\K26Flasher.exe
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
DisableProgramGroupPage=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\K26 SOM QSPI Flasher"; Filename: "{app}\K26Flasher.exe"
Name: "{group}\USB JTAG Driver Tool (Zadig)"; Filename: "{app}\tools\zadig.exe"
Name: "{group}\Quick Start Guide"; Filename: "{app}\docs\USER_GUIDE.md"
Name: "{group}\Uninstall K26 SOM QSPI Flasher"; Filename: "{uninstallexe}"
Name: "{autodesktop}\K26 SOM QSPI Flasher"; Filename: "{app}\K26Flasher.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\K26Flasher.exe"; Description: "Launch K26 SOM QSPI Flasher"; Flags: nowait postinstall skipifsilent
Filename: "{app}\tools\zadig.exe"; Description: "Open USB JTAG Driver Setup (Zadig — first-time setup for FTDI Channel A)"; Flags: nowait postinstall skipifsilent unchecked
