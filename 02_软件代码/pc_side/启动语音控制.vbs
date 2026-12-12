' =====================================================================
' Start the voice control script.
' ---------------------------------------------------------------------
' Double-click this file. It launches voice_control.ps1 in a NORMAL
' window on purpose: during tuning you want to watch the line
'   [heard] "wen du"  confidence 0.93
' printed live, so you can tell whether the recognizer hears you.
'
' Once the phrase list is tuned, change the 1 below to 0 and it will
' run hidden in the background.
'
' Stop it: close that window, or press Ctrl+C inside it.
' =====================================================================

Option Explicit

Dim sh, fso, here
Set sh  = CreateObject("WScript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")

here = fso.GetParentFolderName(WScript.ScriptFullName)
sh.CurrentDirectory = here

sh.Run "powershell -NoProfile -ExecutionPolicy Bypass -File """ & here & "\voice_control.ps1""", 1, False
