# Git 仓库地址

> **这个文件专门放 Git 相关信息**，不写别的。

---

## 一、当前状态

| 项 | 值 |
|---|---|
| **本地仓库路径** | `C:\Users\we\Desktop\云边数智仓储系统_warehouse-system` |
| **分支** | `main` |
| **首次提交** | `85c138b` — feat(v2): 加入 FreeRTOS 任务化与 Bootloader/OTA，整理为可交付资料包 |
| **已跟踪文件** | 438 个 |
| **.git 体积** | 5.5 MB |
| **远端（remote）** | ⚠️ **尚未配置** |
| **是否已推送** | ❌ **未推送**（原因见第三节） |

### 远程仓库地址

```text
（待填）

Gitee :  https://gitee.com/<你的用户名>/<仓库名>.git
GitHub:  https://github.com/<你的用户名>/<仓库名>.git
```

**填好之后，这个仓库就能用下面第三节的命令推送。**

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

## 三、⚠️ 为什么还没推送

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

## 四、怎么推送（两条路，选一条）

### 路线 A：Gitee 码云（推荐 —— 你已有 Gitee SSH Key）

```bash
# ① 在 https://gitee.com 新建一个空仓库（不要勾初始化 README）
#    记下地址，形如 git@gitee.com:用户名/仓库名.git

# ② 配置远端并推送
cd "C:\Users\we\Desktop\云边数智仓储系统_warehouse-system"
git remote add origin git@gitee.com:<你的用户名>/<仓库名>.git
git push -u origin main
```

### 路线 B：GitHub

```bash
# ① 在 https://github.com 新建空仓库
# ② 先把本机公钥加到 GitHub → Settings → SSH and GPG keys
#    （公钥内容：C:\Users\we\.ssh\id_ed25519.pub）
# ③ 配置远端并推送
git remote add origin git@github.com:<你的用户名>/<仓库名>.git
git push -u origin main
```

> 如果 SSH 一直不通，也可以用 HTTPS + Personal Access Token：
> ```bash
> git remote add origin https://<用户名>:<TOKEN>@github.com/<用户名>/<仓库名>.git
> ```
> ⚠️ token 会明文写进 `.git/config`，别提交、别外传。

### 平时怎么更新

```bash
git add -A
git commit -m "改了什么的简述"
git push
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

- [ ] **填入远程仓库地址**（上面对应位置）
- [ ] 建立远端仓库并 `git push -u origin main`
- [ ] 推送后把仓库链接贴回来，我更新到本文件第一节
