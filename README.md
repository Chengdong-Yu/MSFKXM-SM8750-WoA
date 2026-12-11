# Haotian Windows 11 ARM64 Drivers

适用于Xiaomi 15 Pro （`codename:haotian`） Snapdragon 8 Elite（`SM8750`）的 Windows on ARM 开源驱动与脚本仓库。

仅在Windows 11 26H2测试过，因为使用原生DirectX11渲染DWM导致很卡所以没人知道120Hz适配的怎么样，Working in Progress

## 目录结构

```text
.
├── drivers/                  # 驱动源码与运行库 (一些驱动例如Adreno830适配搭载同硬件的全部设备而非仅限haotian)
│   ├── adreno830/            # Adreno 830 显卡驱动套件
│   │   ├── haotiangpu/       # WDDM 2.7 KMD (haotiangpu.sys)
│   │   ├── haotiand3d11/     # Direct3D 11 UMD (haotiand3d11.dll)
│   │   └── haotiand3d12/     # Direct3D 12 UMD (haotiand3d12.dll  功能版本12_1)
│   ├── haotianbuttons/       # 电源键 / 音量键通用按钮 HID 驱动 (ACPI0011)
│   ├── haotiandisplay/       # 屏幕驱动，支持LTPO的可变刷新率(1-120Hz iPhone13Pro做不到系列)，手动最高开启120Hz
│   ├── haotiansoc/           # SM8750 SoC 平台硬件资源扩展驱动
│   ├── haotiantouch/         # 触控屏驱动
│   ├── haotianufs/           # UFS 存储控制器 Storport 驱动
│   ├── haotianwifi/          # Qualcomm Peach v2 (WCN7861) MHI/NDIS Wi-Fi 驱动 (不完善)
│   └── turnip/               # Mesa Turnip Vulkan ARM64 ICD
├── scripts/                  # 脚本，无需多言
│   ├── build_all.sh          # 一键将我的AI Slop代码编译为WoA驱动
│   ├── build_adreno830.sh    # 编译 Adreno 830 KMD + D3D11 UMD+ D3D12 UMD
│   ├── sign_all.ps1          # 签名所有驱动并生成 .cat(别想了我既没有WHQL也没有偷来的证书，需要开启测试模式)
│   └── sign_adreno830.ps1    # 签名 Adreno 830 套件并生成 Catalog
├── LICENSE                   # GNU AGPL-3.0 开源协议
└── README.md                 # 读我.妈的
```

## 构建环境要求

- **编译（WSL / Linux）**：LLVM/Clang（如 `clang-18`、`lld-link-18`、`llvm-dlltool-18`、`llvm-rc-18`、`llvm-cvtres-18`）以及 ARM64 MinGW Sysroot（例如 MSYS2 `clangarm64`，编译 D3D11/D3D12 UMD 需要）。
- **签名（Windows）**：需要那该死的**PowerShell 7+**（`pwsh`）。所有 `.ps1` 脚本均包含 `#Requires -Version 7.0`，不支持 Windows PowerShell 5.1。(我故意的哈哈)

## 快速使用

在仓库根目录执行：

```bash
# 1. 编译全部驱动（WSL）
bash scripts/build_all.sh

# 仅编译 Adreno 830 显卡驱动套件
bash scripts/build_adreno830.sh
```

```powershell
# 2. 签名全部驱动与 .cat 目录文件（PowerShell 7）
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/sign_all.ps1

# 仅签名 Adreno 830 套件
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/sign_adreno830.ps1
```

> 提示：编译脚本会自动探测驱动路径、LLVM 工具链及 `clangarm64` sysroot；如需自定义工具链位置，可通过环境变量 `CLANGARM64_SYSROOT`、`HAOTIAN_RTDIR`、`CLANG` 等覆盖。

## 开源协议

本仓库基于 [GNU Affero General Public License v3.0 (AGPL-3.0)](LICENSE) 协议开源。
