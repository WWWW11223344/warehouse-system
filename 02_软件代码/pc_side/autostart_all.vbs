' =====================================================================
' Warehouse monitor system - background autostart
' ---------------------------------------------------------------------
' Double-click once. It will:
'   1. put a shortcut into the Startup folder (runs at every boot)
'   2. start whatever is not already running, in hidden windows
'   3. show a summary box (suppressed at boot, thanks to the /silent flag)
' Everything is appended to autostart.log.
'
' Order matters: MQTT broker first, then the programs that use it.
' =====================================================================

Option Explicit

Dim sh, fso, wmi, here, startup, logPath
Dim lnk, oldLnk, silentFlag, startedList, skippedList, a

Set sh = CreateObject("WScript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
Set wmi = GetObject("winmgmts:\\.\root\cimv2")

here = fso.GetParentFolderName(WScript.ScriptFullName)
startup = sh.SpecialFolders("Startup")
logPath = here & "\autostart.log"

silentFlag = False
For Each a In WScript.Arguments
    If LCase(a) = "/silent" Then silentFlag = True
Next

startedList = ""
skippedList = ""

' ---------------- 1. install / refresh the startup shortcut ----------------
Set lnk = sh.CreateShortcut(startup & "\WarehouseSystem.lnk")
lnk.TargetPath = "wscript.exe"
lnk.Arguments = """" & WScript.ScriptFullName & """ /silent"
lnk.WorkingDirectory = here
lnk.WindowStyle = 7
lnk.Description = "Warehouse monitor system autostart"
lnk.Save
LogLine "shortcut -> " & startup & "\WarehouseSystem.lnk"

' ---------------- 2. drop the old bridge-only shortcut ----------------
oldLnk = startup & "\OneNET-Bridge.lnk"
If fso.FileExists(oldLnk) Then
    DeleteQuiet oldLnk
    LogLine "removed old shortcut OneNET-Bridge.lnk"
End If

sh.CurrentDirectory = here

' ---------------- 3. MQTT broker on 1884 ----------------
' The windows service mosquitto listens on 1883 with the default config.
' This is a separate process using mosq-demo.conf, our demo bus.
If Running("mosq-demo") Then
    skippedList = skippedList & "MQTT(1884) "
Else
    sh.Run """C:\Program Files\mosquitto\mosquitto.exe"" -c """ & here & "\mosq-demo.conf"" -v", 0, False
    startedList = startedList & "MQTT(1884) "
    WScript.Sleep 2500
End If
LogLine "mqtt checked"

' ---------------- 4. web dashboard on 8899 ----------------
If Running("web_dashboard") Then
    skippedList = skippedList & "Dashboard(8899) "
Else
    sh.Run "cmd /c python -u """ & here & "\web_dashboard.py"" >> """ & here & "\dashboard.log"" 2>&1", 0, False
    startedList = startedList & "Dashboard(8899) "
End If

' ---------------- 5. OneNET bridge ----------------
If Running("onenet_bridge") Then
    skippedList = skippedList & "OneNET bridge "
Else
    sh.Run "cmd /c python -u """ & here & "\onenet_bridge.py"" >> """ & here & "\bridge.log"" 2>&1", 0, False
    startedList = startedList & "OneNET bridge "
End If

' ---------------- 6. AI analysis ----------------
If Running("ai_analysis") Then
    skippedList = skippedList & "AI analysis "
Else
    sh.Run "cmd /c python -u """ & here & "\ai_analysis.py"" --provider bailian --broker 127.0.0.1 --port 1884 >> """ & here & "\ai.log"" 2>&1", 0, False
    startedList = startedList & "AI analysis "
End If

LogLine "done"
LogLine "started: " & startedList
LogLine "skipped: " & skippedList

' ---------------- feedback ----------------
If Not silentFlag Then
    MsgBox "Auto-start installed." & vbCrLf & vbCrLf & _
           "Started now: " & IIf(startedList = "", "none", startedList) & vbCrLf & _
           "Already running: " & IIf(skippedList = "", "none", skippedList) & vbCrLf & vbCrLf & _
           "Next boot will start them automatically, no window, no click." & vbCrLf & _
           "Log: autostart.log", 64, "Warehouse Monitor"
End If


' ---------------- helpers ----------------

Function Running(pat)
    Dim list
    Running = False
    On Error Resume Next
    Set list = wmi.ExecQuery("SELECT ProcessId FROM Win32_Process WHERE CommandLine LIKE '%" & pat & "%'")
    If list.Count > 0 Then Running = True
End Function

Sub LogLine(msg)
    Dim f
    On Error Resume Next
    Set f = fso.OpenTextFile(logPath, 8, True)
    f.WriteLine Now & "  " & msg
    f.Close
End Sub

Sub DeleteQuiet(path)
    On Error Resume Next
    fso.DeleteFile path, True
End Sub

Function IIf(cond, t, f)
    If cond Then IIf = t Else IIf = f
End Function
