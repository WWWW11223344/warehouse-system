# =============================================================================
# 仓储系统 · 语音控制（离线，零硬件）
# =============================================================================
# 用 Windows 自带的 SAPI：
#   · 识别：MS-2052-80-DESK（简体中文，本机已装）
#   · 播报：Microsoft Huihui Desktop - Chinese (Simplified)
#   整个链路不联网 —— SAPI 本地识别引擎是离线的。
#
# 【支持的指令】只用这几个，别的不认
#   温度 / 现在温度 / 现在多少度     -> 播报当前温度
#   湿度 / 现在湿度                 -> 播报当前湿度
#   烟雾 / 烟雾状态                 -> 播报烟雾状态
#   有没有人 / 现在有人吗           -> 播报雷达判定
#   开启报警 / 打开报警 / 报警开     -> 板子红灯 + 蜂鸣器（走 /api/cmd reg=9）
#   解除 / 关闭报警 / 安静 / 停止     -> 解除（走 /api/cmd reg=10）
#   帮助                            -> 播报指令表
#
# 【为什么只做"词表"不做"整句听写"】
#   通用听写（DictationGrammar）能听任意句子，但中文错字率很高，而且会把
#   空调声、电视声都当成话。限定词表后，识别器只在这十几个候选里挑一个，
#   准确率高一个量级，还抗噪 —— 代价是只能认这几个词，正好符合需求。
#
# 【日志】同目录 voice.log：每一条"听到了什么 + 置信度 + 回了什么"都记，
#        调词表就看这个文件。
#
# =============================================================================
# 【2026-12-12 针对"报警响着的时候关不掉"的四处改动】
#   实测 voice.log 发现的现象：报警响着时「温度」还能认出来（0.27 / 0.45），
#   但用户说「关闭报警」时日志里**一行都没有** —— 不是置信度低被挡，
#   是识别器压根没产出候选结果。所以降门槛根本救不了它。真正的原因有三个：
#
#   ① BabbleTimeout 只有 2 秒。蜂鸣器是持续的"类语音噪声"，SAPI 把它归为
#      babble（乱语），2 秒就放弃，于是 8 秒的识别窗口实际只听了 2 秒。
#      -> 改成禁用（[TimeSpan]::Zero），听见真话之前不放弃。
#   ② 词表 25 个词条、其中 6 个是解除类。候选越多，噪声越容易被吸到
#      "开启报警"上，反而把解除类的命中率拉低。
#      -> 拆成两套语法：平时全词表，报警中只留 12 个解除类词（一条查询词都不许有）。
#         搜索空间缩一半以上，这是抗噪最有效的一招。
#   ③ 报警时首选经常不是解除类，但备选（Alternates）里是。
#      -> 报警中翻一遍备选，命中解除类就照办。
#         误解除的代价只是"重新喊一句"，比"关不掉"小得多 —— 这块板子的
#         报警是演示用的，不是真消防回路。
# =============================================================================

Add-Type -AssemblyName System.Speech

$ErrorActionPreference = 'Stop'
$here    = Split-Path -Parent $MyInvocation.MyCommand.Path
$logFile = Join-Path $here 'voice.log'
$API     = 'http://127.0.0.1:8899'

function Write-Log([string]$msg) {
    $line = '{0}  {1}' -f (Get-Date -Format 'MM-dd HH:mm:ss'), $msg
    try { $line | Out-File -FilePath $logFile -Append -Encoding utf8 } catch { }
}

Write-Log '===== 语音控制启动 ====='

# ★【2026-12-12 复核时补的】全局兜底，防止"静默死亡"。
#   实测：19:36:25 之后脚本就没了 —— 进程不存在、日志一个字都没写。
#   原因是 `$ErrorActionPreference = 'Stop'` 把任何非终止错误都升级成终止错误，
#   一旦落在 try/catch 之外，脚本直接退出、控制台窗口直接消失，
#   现场表现为"语音功能凭空没了"，而且完全无从排查。
#   trap 里用 continue 而不是 exit：记完一笔就回到主循环继续跑，
#   宁可多打几行日志，也不能让整个功能自己消失。
trap {
    $where = try { '（第 ' + $_.InvocationInfo.ScriptLineNumber + ' 行）' } catch { '' }
    Write-Log ('!! 已捕获异常：' + $_.Exception.Message + $where)
    continue
}

# ---------------------------------------------------------------- 1. 播报
$synth = New-Object System.Speech.Synthesis.SpeechSynthesizer
$zhVoice = $null
foreach ($v in $synth.GetInstalledVoices()) {
    if ($v.Enabled -and $v.VoiceInfo.Culture.Name -like 'zh*') { $zhVoice = $v; break }
}
if ($null -ne $zhVoice) {
    try { $synth.SelectVoice($zhVoice.VoiceInfo.Name) } catch { }
    Write-Log ('播报语音: ' + $zhVoice.VoiceInfo.Name)
} else {
    Write-Log '播报语音: 没找到中文语音，将用默认（可能读成英文）'
}
$synth.Rate   = -1     # 稍慢一点，现场听着更清楚
$synth.Volume = 100

function Speak([string]$text) {
    Write-Log ('  播报: ' + $text)
    try { $synth.Speak($text) } catch { Write-Log ('  TTS 失败: ' + $_.Exception.Message) }
    # 播完停 350ms 再回到识别循环：外放时识别器会把喇叭里的尾音也收进去，
    # 不隔一下它就会把"摄氏度"听成指令，然后自己回自己一句，来回死循环。
    Start-Sleep -Milliseconds 350
}

# ---------------------------------------------------------------- 2. 词表
# 平时用的全词表
$phrasesFull = @(
    '温度', '现在温度', '温度多少', '现在多少度',
    '湿度', '现在湿度', '湿度多少',
    '烟雾', '烟雾状态',
    '有没有人', '现在有人吗', '人体存在',
    '开启报警', '打开报警', '开报警', '报警开',
    '关闭报警', '解除报警', '解除警报', '关报警', '报警关',
    '恢复原状', '取消报警', '停止报警', '安静', '别响了', '停止', '解除',
    '帮助', '有哪些指令', '你能做什么'
)

# 报警中只用这一套：全部是"让声音停下来"的说法。
# 【为什么不干脆用同一套】候选词越多，噪声越容易被吸到最"像"的那个词上；
# 报警中把"开报警"类词条禁掉，"开启报警"也就不会再被误触发（日志里
# 18:48:20 那条 0.40 的重复「开启报警」就是它自己的播报被自己听回去了）。
$phrasesAlarm = @(
    '解除', '关闭报警', '关报警', '报警关', '解除报警', '解除警报',
    '取消报警', '停止报警', '恢复原状', '安静', '别响了', '停止', '停'
    # ★【绝对不要把"温度/湿度/烟雾/有没有人"加回这里】19:13 我加过，19:21 实测
    #   就翻车了：用户喊「关闭报警」，引擎给的最佳结果是「温度」置信度 0.17 ——
    #   因为这 4 个词给了一个"认错但不贵"的落点，把概率从"停"类词上抽走了。
    #   报警词表里只许放"让声音停下来"的说法，一条查询词都不许有。
    #   （代价：报警响着时问不了温湿度，先解除再问。）
)

function New-PhraseGrammar([string[]]$list) {
    $c = New-Object System.Speech.Recognition.Choices
    # 【必须 [void]】Choices.Add() 返回 int、GrammarBuilder.Append() 返回自身，
    # 在函数里这些返回值会一起进管道 —— 结果 $grammarFull 变成 3 个元素的数组，
    # 后面 $grammarFull.Enabled 就会静默失效（对数组赋属性不报错，只是没用）。
    [void]$c.Add([string[]]$list)
    $b = New-Object System.Speech.Recognition.GrammarBuilder
    [void]$b.Append($c)
    $g = New-Object System.Speech.Recognition.Grammar($b)
    # 备选结果：报警时要靠它从噪声里捞回"解除"（见文件头的 ③）
    try { $g.MaxAlternates = 4 } catch { }
    return $g
}

$grammarFull = New-PhraseGrammar $phrasesFull
$grammarAlarm = New-PhraseGrammar $phrasesAlarm

# ---------------------------------------------------------------- 3. 识别器
$rec = $null
try {
    $ci  = [System.Globalization.CultureInfo]::GetCultureInfo('zh-CN')
    $rec = New-Object System.Speech.Recognition.SpeechRecognitionEngine($ci)
    Write-Log '识别器: 已按 zh-CN 创建'
} catch {
    Write-Log ('识别器: 按 zh-CN 创建失败（' + $_.Exception.Message + '），改用系统默认')
    $rec = New-Object System.Speech.Recognition.SpeechRecognitionEngine
}

$rec.LoadGrammar($grammarFull)
$rec.LoadGrammar($grammarAlarm)
$grammarAlarm.Enabled = $false      # 开机先只开全词表

# 这几个超时决定"多久判定你说完了"。设短一点反应快，但太短会把"温……度"切成两段。
$rec.InitialSilenceTimeout        = [TimeSpan]::FromSeconds(1.5)
$rec.EndSilenceTimeout            = [TimeSpan]::FromMilliseconds(500)
$rec.EndSilenceTimeoutAmbiguous   = [TimeSpan]::FromMilliseconds(700)

# ★【关键改动】原来是 FromSeconds(2)。
#   蜂鸣器一响，麦克风进来的全是持续噪声，SAPI 判为 babble（乱语），
#   2 秒就给放弃。8 秒的窗口实际只听了 2 秒 —— 用户喊三遍都白喊。
#   设成 Zero 会走另一个极端 —— 实测 19:03 那一版就是这么挂的：
#   Zero 把"放弃"这条路整个关掉了，引擎从此永远不认为"初始静默"发生过，
#   InitialSilenceTimeout 形同虚设，每次 Recognize 都要干等满 20 秒才返回
#   （日志：19:03:33~19:04:17 这 44 秒只跑了 2 轮 20 秒的窗口）。
#   而一个 20 秒的长音频段里，引擎只在静音边界处才输出结果；底噪不断，
#   边界就定不下来，"温度""湿度"这种双音节短词等不到输出，只有"开启报警"
#   这种 4 音节的词勉强冲出来（置信度还只有 0.59）。
#   而 7 秒 + 8 秒窗口这个"折中值"同样不行（19:13 实测：报警中连吃 4 次空超时）：
#   7 秒一到，引擎就把整段判成"全是噪声"给拒了，根本撑不到人开口。
#   → 结论：这两个参数不能折中，必须按状态分别取。见主循环 5.2 里的分支。
$rec.BabbleTimeout                = [TimeSpan]::FromSeconds(2)   # 只是初值，主循环每轮按状态改写

# ★【让"温度"这种双音节短词有机会浮出来】
#   现象（19:12）：单说「湿度」0.86、单说「温度」却连候选都没有。
#   原因不是词表里没有它，是 SAPI 对 CFG 结果有一道"置信度否决线"：
#   低于这道线的结果**直接扔掉、返回 null**，于是我们连"有个低分候选"都看不到。
#   默认 14（百分），把它压到 8 —— 低分候选能见到了，再由我们自己的门槛去筛，
#   比"引擎先替我们扔掉"可控得多。
#   键名写错不会抛异常，只会静默无效，所以整段包在 try 里，最坏就是不生效。
try { $rec.UpdateRecognizerSetting('CFGConfidenceRejectionThreshold', 8) } catch { }

try {
    $rec.SetInputToDefaultAudioDevice()
    Write-Log '麦克风: 已打开默认录音设备'
} catch {
    Write-Log ('麦克风: 打开失败 -> ' + $_.Exception.Message)
    Speak '语音控制启动失败，没有找到可用的麦克风'
    exit 1
}

# ---------------------------------------------------------------- 4. 调接口
function Get-State {
    try { return Invoke-RestMethod -Uri ($API + '/api/state') -TimeoutSec 3 }
    catch {
        Write-Log ('  取状态失败: ' + $_.Exception.Message)
        return $null
    }
}

function Send-Cmd([int]$reg) {
    try {
        $body = @{ reg = $reg; value = 1 } | ConvertTo-Json -Compress
        $r = Invoke-RestMethod -Uri ($API + '/api/cmd') -Method Post `
             -ContentType 'application/json' -Body $body -TimeoutSec 6
        Write-Log ('  下发 reg=' + $reg + ' -> ok=' + $r.ok + ' ' + $r.payload)
        return [bool]$r.ok
    } catch {
        Write-Log ('  下发失败: ' + $_.Exception.Message)
        return $false
    }
}

# "让声音停下来"的统一判据，主循环和备选搜索都用它
# ★【踩过的坑】这里原来写的是 '停止'（两个字），而报警词表里有单字「停」——
#   19:29:32 引擎明明给出了「停」置信度 0.98（报警中门槛才 0.3，早过了），
#   却因为这句正则匹配不上，落到 else 播了句"这个指令我还不认识"。
#   所以这里必须用单字「停」兜住 停 / 停止 / 停止报警 一大家子。
#   ★ 以后往报警词表里加词，务必回头确认这里也认它 —— 两处必须同步改。
$RE_STOP = '停|关.*报警|解除|取消报警|报警关|恢复原状|安静|别响'

# ---------------------------------------------------------------- 5. 主循环
Write-Log '等待语音指令...'
Speak '语音控制已启动，请说指令'

# 报警刚打开后的"假装聋"截止时间。
# 【为什么需要】报警中语法里全是"停"类词，而"已开启报警，红灯和蜂鸣器已经启动"
#   这句播报本身是全场最像指令的音频 —— 一旦被麦克风收回一句，就被认成
#   「停止」，于是刚开的报警立刻被自己解除。18:48:20 那次回环就是这么来的。
$muteUntil = Get-Date

# 连续空超时的计数（只为日志看得懂，见 5.2 里的说明）
$nullStreak = 0

$lastCmd   = $null       # 上一条执行过的指令（用来压掉自己的回声）
$lastCmdAt = Get-Date

while ($true) {
    # ---------- 5.1 先看板子在不在报警，据此切换语法 ----------
    # 必须放在识别之前：语法要在这次 Recognize 开始前就切好。
    $stChk   = Get-State
    $alarmOn = $false
    if ($null -ne $stChk -and $null -ne $stChk.status) {
        $alarmOn = (([int]$stChk.status -band 4) -ne 0)
    }
    $grammarFull.Enabled = (-not $alarmOn)
    $grammarAlarm.Enabled = $alarmOn

    # ---------- 5.2 识别 ----------
    # 窗口长度和 babble 超时按"安静/报警"两种状态分别取，理由见下面的注释。
    # （上面两行是失败思路的记录：单纯把窗口拉长会把双音节短词饿死。）
    # 报警时靠循环兜住。
    # 静音窗：刚播完"已开启报警…"的 2 秒内不进识别（理由见上面的 $muteUntil）
    $waitMs = [int](($muteUntil - (Get-Date)).TotalMilliseconds)
    if ($waitMs -gt 0) {
        Write-Log ('  静音窗：等 ' + $waitMs + ' 毫秒再听')
        Start-Sleep -Milliseconds $waitMs
    }

    $res = $null
    try {
        # ★【按状态选参数】不是拍脑袋，是两套各自实测过的配置：
        #   安静：BabbleTimeout 2 秒 + 窗口 8 秒。
        #        18:49 那轮「湿度 0.96」「湿度 0.20」「有没有人 0.95」都在这套下认出来的。
        #   报警：BabbleTimeout Zero + 窗口 20 秒。
        #        19:00 那轮「停止 0.50」就是这套认出来的 —— 蜂鸣器一响，
        #        引擎把所有声音都判成 babble，只有"永不放弃"才能撑到你开口。
        # 【中间值为什么不行】19:13 试过 7 秒 + 8 秒窗口：报警中连吃 4 次空超时、
        #   一个候选都没出。7 秒一到，引擎就把这段判成"全是噪声"给拒了，
        #   根本撑不到你说话。折中在两个极端之间，在这里恰好两头都不占便宜。
        if ($alarmOn) {
            $rec.BabbleTimeout = [TimeSpan]::Zero
            # 断句阈值也压短：蜂鸣器一响，环境里根本没有"静音"，引擎要等
            # 500ms 真静音才肯判定"这句说完了"，于是话憋在里面出不来，
            # 一直拖到 20 秒超时变成一次空超时。压到 250ms 能逼它早点交卷。
            $rec.EndSilenceTimeout          = [TimeSpan]::FromMilliseconds(250)
            $rec.EndSilenceTimeoutAmbiguous = [TimeSpan]::FromMilliseconds(350)
            $winSec = 20
        } else {
            $rec.BabbleTimeout = [TimeSpan]::FromSeconds(2)
            # 安静时恢复常规断句（太短会把"温……度"切成两段）
            $rec.EndSilenceTimeout          = [TimeSpan]::FromMilliseconds(500)
            $rec.EndSilenceTimeoutAmbiguous = [TimeSpan]::FromMilliseconds(700)
            $winSec = 8
        }
        $res = $rec.Recognize([TimeSpan]::FromSeconds($winSec))
    } catch {
        Write-Log ('识别异常: ' + $_.Exception.Message)
        Start-Sleep -Milliseconds 800
        continue
    }

    if ($null -eq $res) {
        # 空超时（窗口内没产出任何能对上词表的结果）。
        # 【为什么要记一点】原来这里一个字都不写，于是"说温度没反应"时
        # 完全看不出识别器在干什么。现在：第一次空超时必记，之后每 10 次记一次，
        # 报警中每次必记 —— 既能看见问题，又不会把日志刷爆。
        $nullStreak++
        if ($alarmOn -or $nullStreak -eq 1 -or ($nullStreak % 10) -eq 0) {
            Write-Log ('（第 ' + $nullStreak + ' 次空超时：这一轮窗口内没听到能对上词表的话）')
        }
        continue
    }
    $nullStreak = 0

    $text = $res.Text
    $conf = $res.Confidence

    # ---------- 5.3 压掉自己的回声 / 连说两遍 ----------
    # 现象（日志 18:48:20）：刚播完"已开启报警"，识别器把这句话又听回去，
    # 又发了一次 reg=9。5 秒内同词且置信度低的一律当回声丢掉。
    if ($null -ne $lastCmd -and $text -eq $lastCmd -and
        ((Get-Date) - $lastCmdAt).TotalSeconds -lt 5 -and $conf -lt 0.6) {
        Write-Log ('  忽略回声/重复:「' + $text + '」（' + ('{0:N2}' -f $conf) + '）')
        continue
    }

    # ---------- 5.4 报警中翻备选，找回"解除" ----------
    if ($alarmOn -and $text -notmatch $RE_STOP -and $null -ne $res.Alternates) {
        foreach ($alt in $res.Alternates) {
            if ($alt.Text -match $RE_STOP -and $alt.Confidence -ge 0.25) {
                Write-Log ('  首选不算解除，取备选:「' + $alt.Text + '」置信度 ' + ('{0:N2}' -f $alt.Confidence))
                $text = $alt.Text
                $conf = [math]::Max($conf, $alt.Confidence)
                break
            }
        }
    }

    # ---------- 5.5 置信度门槛 ----------
    # 【门槛按实测数据定，别拍脑袋】
    #   安静：0.15 —— 真人短词实测 0.94~0.99，余量很大。
    #   报警：0.30 —— 这一改反而比原来的 0.10 高，因为实测把两类结果分得很开：
    #         真人喊「停止」= 0.50（19:00），噪声硬凑成「温度」= 0.17（19:21）。
    #         门槛压到 0.10 等于把 0.17 这种噪声也当指令执行 —— 报警刚开就被
    #         噪声自己解除，比关不掉更糟。0.30 正好落在两堆中间。
    $gate = 0.15
    if ($alarmOn) { $gate = 0.30 }

    Write-Log ('听到:「' + $text + '」置信度 ' + ('{0:N2}' -f $conf) + '  报警=' + $alarmOn + '  门槛=' + $gate)

    if ($conf -lt $gate) {
        # 报警中不播"没听清"：喇叭一响又灌进麦克风，越播越听不清。
        if (-not $alarmOn) { Speak '没听清，请再说一次' }
        else { Write-Log '  低于门槛，报警中不播报（避免自己吵自己）' }
        continue
    }

    # ---------- 5.6 派发 ----------
    # 注意顺序：先判断"开/关报警"，因为报警那两句里也带"报警"；
    # 温度/湿度只差一个字，用整词匹配区分。
    if ($text -match '帮助|指令|做什么') {
        # 答辩时忘词就问它，省得提前背指令表
        if ($alarmOn) { Speak '现在在报警，喊 停 就能停下来' }
        else          { Speak '你可以说：温度、湿度、烟雾、有没有人、开启报警、解除' }
    }
    elseif ($text -match '开.*报警|报警开') {
        if ($alarmOn) {
            # 已经响了还说"开启"—— 别重复下发，直接告诉他怎么说停
            Speak '已经处于报警状态，喊 停 就能停下来'
        }
        elseif (Send-Cmd 9) {
            Speak '已开启报警，红灯和蜂鸣器已经启动'
            # ★ 播完再挡 2 秒（不能放在 Speak 之前：Speak 本身就是阻塞的，
            #   2 秒会被它吃光，等 TTS 说完窗口也过期了）。
            $muteUntil = (Get-Date).AddSeconds(2)
        }
        else                { Speak '开启报警失败，请检查看板程序是否在运行' }
    }
    elseif ($text -match $RE_STOP) {
        if (Send-Cmd 10) { Speak '报警已解除，恢复正常' }
        else             { Speak '解除报警失败，请检查看板程序是否在运行' }
    }
    elseif ($text -match '温度|多少度') {
        # 复用循环开头取到的状态（最多 20 秒前），少发一次 HTTP
        if ($null -ne $stChk -and $null -ne $stChk.temp) {
            $t = [math]::Round([double]$stChk.temp, 1)
            Speak ('当前温度 ' + $t + ' 摄氏度')
        } else { Speak '暂时没有温度数据，请检查板子的网线' }
    }
    elseif ($text -match '湿度') {
        if ($null -ne $stChk -and $null -ne $stChk.humidity) {
            $h = [math]::Round([double]$stChk.humidity, 0)
            Speak ('当前湿度百分之' + $h)
        } else { Speak '暂时没有湿度数据，请检查板子的网线' }
    }
    elseif ($text -match '烟雾') {
        if ($null -ne $stChk -and $null -ne $stChk.smoke) {
            if ([int]$stChk.smoke -eq 1) { Speak '烟雾报警，请立即到现场查看' }
            else                         { Speak '烟雾正常，没有检测到烟雾' }
        } else { Speak '暂时没有烟雾数据' }
    }
    elseif ($text -match '人') {
        if ($null -ne $stChk -and $null -ne $stChk.presence) {
            if ([int]$stChk.presence -eq 1) { Speak '雷达检测到有人' }
            else                            { Speak '当前没有检测到人' }
        } else { Speak '暂时没有雷达数据' }
    }
    else {
        # 报警中识别到"谁都不认识"的东西，八成是噪声被硬凑成词了。
        # 这时候千万不能播报 —— 喇叭一响又灌进麦克风，下一轮直接废。
        # （19:29:32 那次就是这么把后面一整轮拖没的。）
        if (-not $alarmOn) { Speak '这个指令我还不认识' }
        else { Write-Log '  报警中不认识的结果，静默丢弃' }
    }

    $lastCmd   = $text
    $lastCmdAt = Get-Date
}
