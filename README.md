# Haotian Windows 11 ARM64 Drivers

适用于小米 15 Pro（Xiaomi 15 Pro / `haotian` / Snapdragon 8 Elite `SM8750`）的 Windows 11 ARM64 开源驱动与脚本仓库。

## 目录结构

```text
.
├── drivers/                  # 驱动源码与运行库
│   ├── adreno830/            # Adreno 830 显卡驱动套件
│   │   ├── haotiangpu/       # WDDM 2.0 KMD 内核驱动与显示引擎 (haotiangpu.sys)
│   │   ├── haotiand3d11/     # Direct3D 11 用户态驱动 (haotiand3d11.dll)
│   │   └── haotiand3d12/     # Direct3D 12 用户态驱动 (haotiand3d12.dll)
│   ├── haotianbuttons/       # 电源键 / 音量键通用按钮 HID 驱动 (ACPI0011)
│   ├── haotiandisplay/       # LTPO AMOLED 屏幕 EDID / VRR INF 与 Catalog
│   ├── haotiansoc/           # SM8750 SoC 平台硬件资源扩展驱动
│   ├── haotiantouch/         # 触控屏 HID 驱动
│   ├── haotianufs/           # UFS 存储控制器 Storport 驱动
│   ├── haotianwifi/          # Qualcomm Peach v2 (WCN7861) MHI/NDIS Wi-Fi 驱动
│   └── turnip/               # Mesa Turnip Vulkan ARM64 ICD 运行库
├── scripts/                  # 集中管理的编译与签名脚本
│   ├── build_all.sh          # 全量编译所有驱动
│   ├── build_adreno830.sh    # 编译 Adreno 830 KMD + D3D11 + D3D12
│   ├── sign_all.ps1          # 全量签名所有驱动并生成 .cat（需 PowerShell 7）
│   └── sign_adreno830.ps1    # 签名 Adreno 830 套件并生成 Catalog（需 PowerShell 7）
├── LICENSE                   # GNU AGPL-3.0 开源协议
└── README.md
```

## 构建环境要求

- **编译（WSL / Linux）**：LLVM/Clang（如 `clang-18`、`lld-link-18`、`llvm-dlltool-18`、`llvm-rc-18`、`llvm-cvtres-18`）以及 ARM64 MinGW Sysroot（例如 MSYS2 `clangarm64`，编译用户态 D3D11/D3D12 DLL 需要）。
- **签名（Windows）**：**PowerShell 7+**（`pwsh`）。所有 `.ps1` 脚本均包含 `#Requires -Version 7.0`，不支持 Windows PowerShell 5.1。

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

> 提示：编译脚本会自动探测驱动路径、LLVM 工具链及 `clangarm64` sysroot；如需自定义工具链位置，可通过环境变量 `CLANGARM64_SYSROOT`、`HAOTIAN_RTDIR`、`CLANG` 等覆盖，无硬编码主机路径。

## 开源协议

本仓库基于 [GNU Affero General Public License v3.0 (AGPL-3.0)](LICENSE) 协议开源。
