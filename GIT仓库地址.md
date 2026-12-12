# Git 仓库地址

> **这个文件专门放 Git 相关信息**，不写别的。

```text
https://github.com/WWWW11223344/warehouse-system
```

**✅ 已推送成功（2026-12-12）** —— 24 条提交全部推上 GitHub，`main` 已跟踪 `gh/main`，
本地 HEAD 与远端 HEAD 均为 `ddfea8b`。

---

## 一、当前状态（2026-12-12 实测）

| 项 | 值 |
|---|---|
| **本地仓库路径** | `G:\仓储环境监测与AI分析系统\别人的   云边数智仓储系统_warehouse-system\云边数智仓储系统_warehouse-system`（**路径里有三个空格，用引号包住**） |
| **分支** | `main` |
| **提交总数** | 24 条 |
| **最新提交** | `ddfea8b` chore(repo): 让全部源码归位到 Git —— 加忽略规则、补遗漏资产、修正配置漂移 |
| **是否已推送** | ✅ 已推送，`main` 与 `gh/main` 同步于 `ddfea8b` |
| **工作区** | 干净 |

### 远程仓库地址（三个 remote）

```text
gh    git@github.com:WWWW11223344/warehouse-system.git   ← 主用，可写，已推送 ✅
mine  git@gitee.com:wwwwxy666/warehouse-system.git       ← 备用，Gitee 上仓库尚未创建
origin git@gitee.com:zhouyu-city/warehouse-system.git    ← 原作者的仓库，本账号无写权限
```

**账号与凭据（已实测确认）**

| 项 | 值 |
|---|---|
| GitHub 登录名 | `WWWW11223344` |
| GitHub SSH 认证 | `Hi WWWW11223344! You've successfully authenticated` ✅ |
| Gitee 登录名 | `wwwwxy666`（`ssh -T` 返回 `Hi wwwwxy666(@wwwwxy666)!`）✅ |
| 凭据方式 | **SSH 私钥**，两边共用同一把；系统里**没有** HTTPS 令牌，也没有 `credential.helper` |
| 待建 | Gitee 侧 `wwwwxy666/warehouse-system` 仓库还没建（`ls-remote` 404），要用再建 |

### 日常推送

```bash
cd "G:/仓储环境监测与AI分析系统/别人的   云边数智仓储系统_warehouse-system/云边数智仓储系统_warehouse-system"
git add -A
git commit -m "改了什么的简述"
git push          # 已设置 upstream，不用再带 -u
```

> ⚠️ **别用 `origin` 的 gitee 地址推送** —— 那是原作者 zhouyu-city 的仓库，本账号没有写权限，
> 推上去只会得到 `Repository not found`（403/404 混同）。

<!-- 以下为 2026-11 那一轮的历史记录，保留作教训存档；其中的路径 C:\Users\we\Desktop\ 已失效 -->

### 历史：Gitee 首次推送记录

```text
Gitee SSH  :  git@gitee.com:zhouyu-city/warehouse-system.git
Gitee HTTPS:  https://gitee.com/zhouyu-city/warehouse-system.git
网页访问    :  https://gitee.com/zhouyu-city/warehouse-system
```

**账号信息（已实测确认）**

| 项 | 值 |
|---|---|
| Gitee **登录名** | `zhouyucheng` ← **不要用在 URL 里** |
| Gitee **个性地址**（URL 用这个） | **`zhouyu-city`** ← SSH/HTTPS 都靠它 |
| 仓库路径 | `warehouse-system` |
| SSH 认证结果 | `Hi zhouyucheng(@zhouyu-city)! You've successfully authenticated` ✅ |
| 私钥 | `C:\Users\we\.ssh\id_ed25519`（**有 passphrase**，每次 push 要输一次） |
| 公钥指纹 | `SHA256:c38kMFt/qUJ6OeT99DBR2l3x1rlG5vjyoBWF1hWTwEo` |

> `origin` 已经在本地配好了，**只需在 Gitee 上建好空仓库，然后 `git push -u origin main`。**

---

## 二、本地仓库信息

```bash
cd "C:\Users\we\Desktop\云边数智仓储系统_warehouse-system"

git log --oneline          # 看提交历史
git status                 # 看工作区状态
git ls-files | wc -l       # 已跟踪文件数（Windows: (git ls-files).Count）
```

**已做的仓库配置**（只对这个仓库生效）：

```bash
git config core.quotepath false   # 中文文件名正常显示（否则会显示 \351\241...）
git config core.autocrlf false    # 不自动改行尾（源码含 GBK+CRLF 与 UTF-8+LF 混合）
```

> ⚠️ `autocrlf=false` 很重要：本工程的 `firmware/**` 是 **GBK + CRLF**，
> `.uvprojx` / `.md` 是 **UTF-8 + LF**。开着 autocrlf 会把行尾搅乱，导致 diff 全是噪声。

---

## 三、推送前卡在哪（已解决）

三个原因，按重要性排：

```text
① 沙箱网络受限
   实测：GitHub SSH  → Permission denied (publickey)
        Gitee  SSH  → 连接超时（12 秒无响应）
   → 出网能力受限，无法建立推送连接

② 没有远端仓库地址
   你还没有告诉我要推到哪个仓库（用户名/仓库名）

③ 没有可用的推送凭据
   本机有 SSH 私钥 ~/.ssh/id_ed25519，但：
     · 注释是 "Gitee SSH Key"（说明是给码云用的）
     · 公钥指纹 SHA256:c38kMFt/qUJ6OeT99DBR2l3x1rlG5vjyoBWF1hWTwEo
     · GitHub 侧未注册这把钥匙（认证被拒）
   也没有 HTTPS 的账号密码/token（无 credential store）
```

**所以现在是一个"已经提交、随时可推"的本地仓库**，只差一个远端地址 + 能出网。

---

## 四、推送步骤（只差两步）

### 第 1 步：在 Gitee 上建一个**空**仓库

```text
① 打开 https://gitee.com/projects/new
   或：gitee.com → 右上角 "+" → 新建仓库

② 填写：
   仓库名称   warehouse-system          ← 必须是这个（要和本地 origin 对上）
   仓库路径   warehouse-system
   开源/私有  都可以（含项目书和硬件资料，建议先私有）

③ ⚠️ 三个勾选项【全部不要勾】：
   □ 使用 Readme 文件初始化这个仓库
   □ 使用 .gitignore 文件初始化这个仓库
   □ 使用开源许可证初始化这个仓库

   ★ 勾了会在远端先产生一个提交，和本地历史冲突，push 会被拒绝。
     真勾了也能救：git push -u origin main --force

④ 点「创建」
```

### 第 2 步：推送

```bash
cd "C:\Users\we\Desktop\云边数智仓储系统_warehouse-system"
git push -u origin main
```

会问私钥的 passphrase（就是刚才 `ssh -T` 输的那个），输完回车。

**成功的样子**：

```text
Enumerating objects: 449, done.
Counting objects: 100% (449/449), done.
...
To gitee.com:zhouyu-city/warehouse-system.git
 * [new branch]      main -> main
branch 'main' set up to track 'origin/main'.
```

### 推完自检

```bash
git remote -v        # origin  git@gitee.com:zhouyu-city/warehouse-system.git
git log --oneline    # 应有 3 条提交
git status           # Your branch is up to date with 'origin/main'
```

然后浏览器打开 https://gitee.com/zhouyu-city/warehouse-system 应能看到全部文件。

### 平时更新

```bash
git add -A
git commit -m "改了什么的简述"
git push
```

---

## 四之二、那三次 404 是怎么来的（重要教训）

这部分是真踩过的，记下来避免以后重犯。

### 第一次：占位符没替换

```text
git remote add origin git@gitee.com:xxxxxxx/warehouse-system.git
                                        ↑ 占位符原样贴进去了
```

### 第二次：拿【登录名】当【个性地址】

```text
ssh -T git@gitee.com 的输出：
  Hi zhouyucheng(@zhouyu-city)! You've successfully authenticated...

据此推断个性地址是 zhouyucheng → 配成
  git@gitee.com:zhouyu-city/warehouse-system.git
→ 仍然 404

★ 错在：那串是【登录名】，而 SSH 地址要的是【个性地址】。
  两者可以完全不同：
    登录名   zhouyucheng
    个性地址 zhouyu-city        ← 这个才是 URL 里的那一段

### 正确做法：不要推断，直接看网页地址栏

  打开仓库页面 → 地址栏 https://gitee.com/zhouyu-city/warehouse-system
                                    ↑ 这就是个性地址
  或仓库首页 →「克隆/下载」→ SSH → 复制整行
```

### 教训

```text
① Gitee 的 404 有四种含义，报的都是同一个错：
     账号路径错 / 个性地址错 / 仓库路径错 / 仓库没建
   → 只能用【网页上的地址】作为唯一可信来源

② SSH 欢迎信息里的用户名 ≠ URL 里的路径名
   → Hi <登录名>(@<昵称>) 都不是个性地址

③ 最省时间的顺序：
   ls-remote 报 404 → 立刻去网页复制克隆地址 → set-url → push
   而不是去猜账号
```

### 最终正确配置

```text
git@gitee.com:zhouyu-city/warehouse-system.git
```

---

## 四之三、推送记录（首次成功）

```text
C:\Users\we\Desktop\云边数智仓储系统_warehouse-system>git push -u origin main
Enter passphrase for key '/c/Users/we/.ssh/id_ed25519':
Enumerating objects: 458, done.
Counting objects: 100% (458/458), done.
Delta compression using up to 20 threads
Compressing objects: 100% (452/452), done.
Writing objects: 100% (458/458), 4.91 MiB | 5.97 MiB/s, done.
Total 458 (delta 48), reused 0 (delta 0), pack-reused 0 (from 0)
remote: Resolving deltas: 100% (48/48), done.
remote: Powered by GITEE.COM [1.1.23]
To gitee.com:zhouyu-city/warehouse-system.git
 * [new branch]      main -> main
branch 'main' set up to track 'origin/main'.
```

| 项 | 值 |
|---|---|
| 首次推送时间 | 2026-11 |
| 推送对象 | 458 个（含 tree/blob） |
| 传输体积 | 4.91 MiB |
| 推上去的提交 | 4 条（`85c138b` → `88eb7f8`） |
| 跟踪文件 | 439 个 |

### 小提示：在 cmd 里打开网址

```text
❌ 直接敲  https://gitee.com/zhouyu-city/warehouse-system
   → 报 "'https:' 不是内部或外部命令"

✅ 用 start
   start https://gitee.com/zhouyu-city/warehouse-system
```

---

## 五、这个仓库里有什么

```text
438 个文件，分三部分：

00_项目书/          1 份完整项目书 + 云端截图 + 7 张接线图
01_硬件资料/        9 份硬件文档（每个模块一份）
02_软件代码/        完整源码
    ├── firmware/apps/bootloader/    v2：校验 + 搬运 + 跳转
    ├── firmware/apps/freertos/      v2：5 个任务 + IPC
    ├── firmware/apps/baremetal/     v1：裸机版 + 15 个诊断固件
    ├── firmware/third_party/FreeRTOS/
    ├── protocol/                    两端共用协议层（CRC16/CRC32/分帧）
    ├── gateway/                     GEC6818 Linux 网关
    ├── tools/                       ota_test / ota_fault_test / 模拟器 / 看板
    └── docs/                        00~11 共 12 份技术文档
```

**被 `.gitignore` 挡掉的东西**（不会进仓库）：

```text
编译产物   build/  build-arm/  *.o  *.axf  *.hex  *.bin  *.map  *.sct
Keil 中间件 Listings/  Objects/  *.uvguix.*  JLinkLog.txt  JLinkSettings.ini
运行数据   *.db  *.db-wal  *.db-shm  *.log
Python     __pycache__/  *.pyc
编辑器     .vscode/  .idea/
生成物     config/generated/  gateway/config/gateway.conf
```

---

## 六、提交前自检（以后改完代码照这个走一遍）

```text
□ git status 里没有 build/ 或 *.axf 之类的编译产物
□ 文件名在 git 里显示正常（不是 \351\241\... 这种转义）
□ 改的是 .uvprojx，记得同时确认 IROM 没被 Keil 改回默认值
□ commit message 写清"改了什么 + 为什么"
```

---

## 七、待办

- [x] **填入远程仓库地址** → `git@gitee.com:zhouyu-city/warehouse-system.git`
- [x] 本地 `origin` 已配置
- [x] 在 Gitee 建空仓库 `warehouse-system`（个性地址 `zhouyu-city`）
- [x] `git push -u origin main` → **458 对象 / 4.91 MiB，成功**
