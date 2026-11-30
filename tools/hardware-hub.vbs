' Hidden launcher for the hardware hub (used by the Startup shortcut).
'
' NOTE: this file must stay ASCII-only. Windows Script Host reads .vbs in the
' system ANSI codepage, not UTF-8 -- non-ASCII comments get mis-decoded and can
' break the statements below.
Set fso = CreateObject("Scripting.FileSystemObject")
Set sh  = CreateObject("WScript.Shell")
here = fso.GetParentFolderName(WScript.ScriptFullName)
sh.CurrentDirectory = here
sh.Run "cmd /c python hardware-hub.py >> hardware-hub.log 2>&1", 0, False
