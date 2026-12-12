' =====================================================================
' Restart the three Python services after a code change.
' ---------------------------------------------------------------------
' Double-click this file. It will:
'   1. terminate the running web_dashboard.py / onenet_bridge.py /
'      ai_analysis.py
'   2. relaunch all three, hidden, in the same order and with exactly
'      the same arguments that autostart_all.vbs uses
'   3. show a short summary box
'
' The MQTT broker (mosq-demo on port 1884) is NOT touched.
'
' Kept in plain ASCII on purpose: WScript reads .vbs as ANSI, so any
' Chinese written as UTF-8 would show up as garbage in the message box.
' =====================================================================

Option Explicit

Dim sh, fso, wmi, here, p, killed

Set sh  = CreateObject("WScript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
Set wmi = GetObject("winmgmts:\\.\root\cimv2")

here = fso.GetParentFolderName(WScript.ScriptFullName)
killed = 0

' ---- 1. stop the old instances ----
For Each p In wmi.ExecQuery("SELECT ProcessId,CommandLine FROM Win32_Process WHERE Name='python.exe' OR Name='pythonw.exe'")
    If IsTarget(p.CommandLine & "") Then
        On Error Resume Next
        p.Terminate
        If Err.Number = 0 Then killed = killed + 1
        Err.Clear
        On Error GoTo 0
    End If
Next

WScript.Sleep 1500

' ---- 2. start them again, hidden ----
' Order matters: the page has nothing to show until the bridge is up,
' so keep the same order as autostart_all.vbs.
sh.CurrentDirectory = here
sh.Run "cmd /c python -u """ & here & "\web_dashboard.py"" >> """ & here & "\dashboard.log"" 2>&1", 0, False
WScript.Sleep 1000
sh.Run "cmd /c python -u """ & here & "\onenet_bridge.py"" >> """ & here & "\bridge.log"" 2>&1", 0, False
WScript.Sleep 1000
sh.Run "cmd /c python -u """ & here & "\ai_analysis.py"" --provider bailian --broker 127.0.0.1 --port 1884 >> """ & here & "\ai.log"" 2>&1", 0, False

MsgBox "Services restarted." & vbCrLf & vbCrLf & _
       "Stopped old process(es): " & killed & vbCrLf & _
       "Started: dashboard(8899) + OneNET bridge + AI analysis" & vbCrLf & vbCrLf & _
       "Wait about 30 seconds, then the screen panel and the OneNET" & vbCrLf & _
       "console both refresh. Reload the dashboard page too." & vbCrLf & vbCrLf & _
       "Logs: dashboard.log  bridge.log  ai.log", 64, "Warehouse Monitor"

' ---- helpers ----

Function IsTarget(cmd)
    Dim c
    c = LCase(cmd)
    IsTarget = (InStr(c, "web_dashboard.py") > 0) _
            Or (InStr(c, "ai_analysis.py") > 0) _
            Or (InStr(c, "onenet_bridge.py") > 0)
End Function
