# Project Silicium UEFI：Nothing Phone (2)

**简体中文**

Nothing Phone (2)（代号 **Pong**，SoC **SM8475**）的 UEFI 固件源码。本仓库包含 Mu-Silicium UEFI 工程和供 UniXNU 使用的 Pong 板级配置。

## 说明

Pong 平台使用 ARM64 和高通 SM8475 配置，显示缓冲区为 1080 × 2412，并使用 Pong 设备树。板级文件位于 `Platforms/Nothing/pongPkg`。UniXNU 与 DarwinBoot 的应用和驱动集成已加入 Pong 的 DSC/FDF 配置。

## 资源

- [UniXNU-pong](https://github.com/Chengdong-Yu/UniXNU-pong)
- [UniXNU 文档](https://unixnu.com)

### 如何构建 UEFI 固件？

克隆本仓库及其子模块，并将其与 UniXNU 核心仓库放在同级目录。构建 UniXNU 集成版 Pong 固件：

```sh
git clone --recurse-submodules https://github.com/Chengdong-Yu/uefi-pong
git clone --recurse-submodules https://github.com/UniXNU/UniXNU
cd uefi-pong
python3 -m pip install -r pip-requirements.txt
./setup_env.sh -p apt
bash scripts/build-firmware.sh
```

如果 UniXNU 核心仓库位于其他位置，可设置 `UNIXNU_ROOT`。在 Debian/Ubuntu 上，`setup_env.sh -p apt` 用于安装构建依赖。若只需构建基础 UEFI 目标而不集成 UniXNU DarwinBoot，可使用 Mu-Silicium 构建命令：

```sh
python3 -m pip install -r pip-requirements.txt
python3 build_uefi.py -d pong
```

`scripts/build-bootimg.py` 可将固件卷和 Pong DTB 打包为 Android boot image v4 容器
## 致谢

本源码基于 [Project Silicium / Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)、Project Mu，以及子模块所引用的 Qualcomm 和 ARM 平台包。Pong 硬件配置参考公开的 Mu-Silicium Pong 板级包和 Nothing SM8475 设备树。

## 许可证

Mu-Silicium 使用 BSD-2-Clause-Patent 许可证，上游 GPL 例外条款见许可证文件。各源码文件保留其 SPDX 标记。
