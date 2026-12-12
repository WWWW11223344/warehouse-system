' =====================================================================
' Restart AI analysis only (does NOT touch MQTT / dashboard / OneNET)
'
' Why this script exists:
'   autostart_all.vbs launches ai_analysis.py with window style 0
'   (hidden), so there is no window to close. Double-click this file
'   instead: it kills the old hidden process and restarts a new one
'   with the same arguments, appending to ai.log.
'
' When to run it:
'   after editing ai_analysis.py (prompt / rule text), because the old
'   copy is still running from memory.
' =====================================================================
Option Explicit

Dim sh, fso, wmi, here, killed, alive, p

Set sh  = CreateObject("WScript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
Set wmi = GetObject("winmgmts:\\.\root\cimv2")

here = fso.GetParentFolderName(WScript.ScriptFullName)

' ---- 1. terminate the running ai_analysis.py ----
killed = 0
For Each p In wmi.ExecQuery("SELECT ProcessId,CommandLine FROM Win32_Process WHERE Name='python.exe' OR Name='pythonw.exe'")
    If InStr(LCase(p.CommandLine & ""), "ai_analysis.py") > 0 Then
        On Error Resume Next
        p.Terminate
        If Err.Number = 0 Then killed = killed + 1
        Err.Clear
        On Error GoTo 0
    End If
Next

WScript.Sleep 1500

' ---- 2. restart hidden, same arguments, append to ai.log ----
sh.CurrentDirectory = here
sh.Run "cmd /c python -u """ & here & "\ai_analysis.py"" --provider bailian --broker 127.0.0.1 --port 1884 >> """ & here & "\ai.log"" 2>&1", 0, False

WScript.Sleep 4000

' ---- 3. confirm the new process is up ----
alive = ""
For Each p In wmi.ExecQuery("SELECT ProcessId,CommandLine FROM Win32_Process WHERE Name='python.exe' OR Name='pythonw.exe'")
    If InStr(LCase(p.CommandLine & ""), "ai_analysis.py") > 0 Then
        alive = "PID " & p.ProcessId
    End If
Next

If alive = "" Then
    MsgBox "Stopped " & killed & " old process(es), but the new one did not start." & vbCrLf & vbCrLf & _
           "Check the last lines of ai.log, or just reboot the PC" & vbCrLf & _
           "(autostart will pick up the new code).", 48, "AI analysis restart FAILED"
Else
    MsgBox "AI analysis restarted: " & alive & vbCrLf & vbCrLf & _
           "Stopped old process(es): " & killed & vbCrLf & _
           "After about 30 seconds the advice on the screen will use the new wording" & vbCrLf & _
           "(no more humidifier / dehumidifier / air-conditioner suggestions).", _
           64, "AI analysis restarted OK"
End If
