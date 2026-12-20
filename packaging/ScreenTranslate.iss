#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef StageDir
  #define StageDir "..\out\release\installer_staging"
#endif
#ifndef OutputDir
  #define OutputDir "..\out\release"
#endif
#ifndef RepoRoot
  #define RepoRoot ".."
#endif

[Setup]
AppId={{7E8A5C92-4B3D-4F1A-9E6B-2C8D0A4F11E3}
AppName=ScreenTranslate
AppVersion={#AppVersion}
AppVerName=ScreenTranslate {#AppVersion}
AppPublisher=ScreenTranslate Project
DefaultDirName={localappdata}\Programs\ScreenTranslate
DefaultGroupName=ScreenTranslate
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=ScreenTranslate-Setup-{#AppVersion}-x64
SetupIconFile={#RepoRoot}\apps\host\resources\app.ico
UninstallDisplayIcon={app}\ScreenTranslate.exe
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no
AllowNoIcons=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut / 创建桌面快捷方式"; GroupDescription: "Additional icons:"; Flags: unchecked

[Dirs]
Name: "{app}\models"

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs; Excludes: "models\*.gguf"

[Icons]
Name: "{group}\ScreenTranslate"; Filename: "{app}\ScreenTranslate.exe"; WorkingDir: "{app}"
Name: "{group}\Download Translation Model (Hy-MT3-1.8B)"; Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\scripts\download_model.ps1"""; WorkingDir: "{app}"
Name: "{group}\Enable GPU Acceleration (NVIDIA CUDA)"; Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\scripts\download_cuda.ps1"""; WorkingDir: "{app}"
Name: "{group}\README"; Filename: "{app}\README.md"
Name: "{group}\Uninstall ScreenTranslate"; Filename: "{uninstallexe}"
Name: "{autodesktop}\ScreenTranslate"; Filename: "{app}\ScreenTranslate.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\scripts\download_model.ps1"""; Description: "Auto-detect fastest mirror and download 1.8B model (~1.78 GiB) / 自动测速并下载 1.8B 翻译模型"; Flags: postinstall nowait skipifsilent
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\scripts\download_cuda.ps1"""; Description: "Optional: Download NVIDIA CUDA 13.5 GPU acceleration (~625 MiB) / 可选：下载 N 卡 GPU 加速包"; Flags: postinstall nowait skipifsilent unchecked
Filename: "{app}\ScreenTranslate.exe"; Description: "Launch ScreenTranslate / 启动 ScreenTranslate"; Flags: postinstall nowait skipifsilent unchecked
