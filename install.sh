#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SKIP_PACKAGES=0

for arg in "$@"; do
    case "$arg" in
        --no-packages) SKIP_PACKAGES=1 ;;
        -h|--help)
            echo "Usage: ./install.sh [--no-packages]"
            echo "  --no-packages  Skip pacman/AUR package installation"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg"
            exit 1
            ;;
    esac
done

if [ "$(id -u)" -eq 0 ]; then
    echo "Запускай install.sh от обычного пользователя (не root)."
    exit 1
fi

IS_LAPTOP=0
if compgen -G "/sys/class/power_supply/BAT*" >/dev/null 2>&1; then
    IS_LAPTOP=1
fi

install_packages() {
    echo "[1/7] Установка официальных пакетов (pacman)..."
    mapfile -t pkgs < <(grep -vE '^\s*(#|$)' "$REPO_DIR/packages/pacman.txt")
    sudo pacman -Syu --needed --noconfirm "${pkgs[@]}"

    if grep -qi "GenuineIntel" /proc/cpuinfo; then
        sudo pacman -S --needed --noconfirm intel-ucode intel-media-driver vulkan-intel
    elif grep -qi "AuthenticAMD" /proc/cpuinfo; then
        sudo pacman -S --needed --noconfirm amd-ucode libva-mesa-driver vulkan-radeon
    fi

    echo "[2/7] Установка yay и AUR-пакетов..."
    if ! command -v yay >/dev/null 2>&1; then
        tmp_yay="$(mktemp -d)"
        git clone https://aur.archlinux.org/yay-bin.git "$tmp_yay/yay-bin"
        (cd "$tmp_yay/yay-bin" && makepkg -si --noconfirm)
        rm -rf "$tmp_yay"
    fi
    yay -S --needed --noconfirm ungoogled-chromium-bin
}

install_user_configs() {
    echo "[3/7] Копирование пользовательских конфигов..."
    mkdir -p \
        "$HOME/.config/hypr" \
        "$HOME/.config/waybar" \
        "$HOME/.config/kitty" \
        "$HOME/.config/fuzzel" \
        "$HOME/.config/mako" \
        "$HOME/.config/gtk-3.0" \
        "$HOME/.config/gtk-4.0" \
        "$HOME/.config/pipewire/pipewire.conf.d" \
        "$HOME/.config/systemd/user" \
        "$HOME/.local/bin" \
        "$HOME/.local/src/waybar-audio-mixer" \
        "$HOME/.local/share/icons/waybar" \
        "$HOME/.local/share/icons/apps" \
        "$HOME/Pictures/wallpapers" \
        "$HOME/Pictures/Screenshots"

    cp -f "$REPO_DIR/config/hypr/"* "$HOME/.config/hypr/"
    cp -f "$REPO_DIR/config/kitty/kitty.conf" "$HOME/.config/kitty/"
    cp -f "$REPO_DIR/config/fuzzel/fuzzel.ini" "$HOME/.config/fuzzel/"
    cp -f "$REPO_DIR/config/mako/config" "$HOME/.config/mako/"
    cp -f "$REPO_DIR/config/gtk-3.0/settings.ini" "$HOME/.config/gtk-3.0/"
    cp -f "$REPO_DIR/config/gtk-4.0/settings.ini" "$HOME/.config/gtk-4.0/"
    cp -f "$REPO_DIR/config/pipewire/pipewire.conf.d/99-input-denoising.conf" "$HOME/.config/pipewire/pipewire.conf.d/"
    cp -f "$REPO_DIR/config/systemd/user/"* "$HOME/.config/systemd/user/"
    cp -f "$REPO_DIR/config/chromium-flags.conf" "$HOME/.config/"
    cp -f "$REPO_DIR/config/electron-flags.conf" "$HOME/.config/"

    sed "s|__HOME__|$HOME|g" "$REPO_DIR/config/waybar/config.jsonc" > "$HOME/.config/waybar/config.jsonc"
    sed "s|__HOME__|$HOME|g" "$REPO_DIR/config/waybar/style.css" > "$HOME/.config/waybar/style.css"
    sed "s|__HOME__|$HOME|g" "$REPO_DIR/config/waybar/pins.json" > "$HOME/.config/waybar/pins.json"

    cp -f "$REPO_DIR/shell/bashrc" "$HOME/.bashrc"
    cp -f "$REPO_DIR/shell/bash_profile" "$HOME/.bash_profile"
}

install_scripts_and_assets() {
    echo "[4/7] Установка скриптов, иконок, обоев и сборка waybar-audio-mixer..."
    cp -f "$REPO_DIR/local/bin/"* "$HOME/.local/bin/"
    chmod +x "$HOME/.local/bin/"*

    cp -f "$REPO_DIR/local/share/icons/waybar/"* "$HOME/.local/share/icons/waybar/"
    cp -f "$REPO_DIR/local/share/icons/apps/"* "$HOME/.local/share/icons/apps/"
    cp -f "$REPO_DIR/wallpapers/"* "$HOME/Pictures/wallpapers/"

    cp -f "$REPO_DIR/local/src/waybar-audio-mixer/main.c" "$HOME/.local/src/waybar-audio-mixer/main.c"
    if command -v gcc >/dev/null 2>&1 && pkg-config --exists gtk+-3.0 gtk-layer-shell-0 libpulse libpulse-mainloop-glib; then
        gcc -O2 "$HOME/.local/src/waybar-audio-mixer/main.c" \
            -o "$HOME/.local/bin/waybar-audio-mixer" \
            $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 libpulse libpulse-mainloop-glib) -lm
    fi
}

install_system_configs() {
    echo "[5/7] Установка системных конфигов (/etc и тема SDDM)..."
    sudo mkdir -p /etc/default /etc/sddm.conf.d /etc/sysctl.d /etc/systemd /etc/tmpfiles.d /etc/sudoers.d /etc/tlp.d /usr/share/sddm/themes/obscure

    sudo cp -f "$REPO_DIR/system/etc/default/earlyoom" /etc/default/earlyoom
    sudo cp -f "$REPO_DIR/system/etc/sddm.conf.d/theme.conf" /etc/sddm.conf.d/theme.conf
    sudo cp -f "$REPO_DIR/system/etc/sysctl.d/99-vm-zram-parameters.conf" /etc/sysctl.d/99-vm-zram-parameters.conf
    sudo cp -f "$REPO_DIR/system/etc/systemd/zram-generator.conf" /etc/systemd/zram-generator.conf
    sudo cp -rf "$REPO_DIR/system/sddm/obscure/"* /usr/share/sddm/themes/obscure/

    sudo install -m 440 "$REPO_DIR/system/etc/sudoers.d/bluetooth-toggle" /etc/sudoers.d/bluetooth-toggle

    if [ "$IS_LAPTOP" -eq 1 ]; then
        sudo cp -f "$REPO_DIR/system/etc/tlp.d/00-laptop-power.conf" /etc/tlp.d/00-laptop-power.conf
        if grep -qw "deep" /sys/power/mem_sleep 2>/dev/null; then
            sudo cp -f "$REPO_DIR/system/etc/tmpfiles.d/mem-sleep.conf" /etc/tmpfiles.d/mem-sleep.conf
        fi
    fi
}

enable_services() {
    echo "[6/7] Включение системных и пользовательских сервисов..."
    sudo systemctl enable NetworkManager sddm earlyoom fstrim.timer paccache.timer
    if [ "$IS_LAPTOP" -eq 1 ]; then
        sudo systemctl enable tlp tlp-pd
        sudo systemctl disable --now power-profiles-daemon 2>/dev/null || true
        sudo usermod -aG input "$USER"
    fi
    if grep -qi "GenuineIntel" /proc/cpuinfo; then
        sudo systemctl enable thermald
    fi

    systemctl --user daemon-reload 2>/dev/null || true
    systemctl --user enable --now screenshots-cleanup.timer 2>/dev/null || true
}

if [ "$SKIP_PACKAGES" -eq 0 ]; then
    install_packages
fi
install_user_configs
install_scripts_and_assets
install_system_configs
enable_services

echo "[7/7] Готово. Перезагрузи систему: sudo reboot"
