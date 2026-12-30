# my-arch

![Рабочий стол my-arch](assets/desktop.png)
![Тайлинг my-arch](assets/tiling.png)

> какже имбово тут все.

Конфигурация Arch Linux + Hyprland + Waybar для ноутбуков и ПК: минималистичный тайлинг, низкое энергопотребление (TLP + глубокий сон + VA-API), чистая сборка без лишних пакетов.

> Установка через ИИ-агента (OpenCode, Claude Code, Antigravity, Codex): см. [AGENTS.md](AGENTS.md) - там описаны проверки железа, подгонка под конкретный ноутбук (тачпад, батарея, Wi-Fi, GPU) и чеклист верификации.

## Что внутри

- **WM и оболочка:** Hyprland (конфиг на Lua + кастомный бинарный tree-layout), Waybar, kitty, fuzzel, mako, hypridle, hyprlock, hyprsunset, swaybg, SDDM (тема `obscure`).
- **Питание и производительность:** TLP (`BAL` от сети, `SAV` от батареи, PCIe ASPM, отключение турбобуста на батарее), `deep` (S3) сон там где поддерживается, `zram`, `earlyoom`, авто-отключение анимаций Hyprland на батарее (`hypr-power-watch`), аппаратное декодирование видео в Chromium.
- **Скрипты (`local/bin`):** смена обоев (`wall-cycle`, `setwall`), скриншоты с копированием в буфер (`screenshot`), автоблокировка тачпада во время печати (`touchpad-typing-guard`), переключение Bluetooth без расхода в простое (`bt-toggle`), проверка обновлений в Waybar (`arch-updates-check`, `arch-updates-run`), меню горячих клавиш (`keybindings-menu`), микшер звука (`waybar-audio-mixer` собирается из исходника на C).
- **Обои (`wallpapers/`):** 6 готовых обоев.
- **Адаптация под любое железо:** `install.sh` сам определяет Intel/AMD, наличие батареи и поддержку `deep` sleep; локальные правки под конкретный экран или тачпад кладутся в `~/.config/hypr/local.lua`.

---

## Установка с нуля (после разметки и форматирования диска)

Предполагается, что разделы уже размечены, отформатированы и смонтированы:
- корень в `/mnt`
- EFI-раздел в `/mnt/boot`

### 1. Базовая установка (`pacstrap`)

Для процессора **Intel**:

```bash
pacstrap -K /mnt base base-devel linux linux-firmware intel-ucode networkmanager sudo nano git efibootmgr
```

Для процессора **AMD** замени `intel-ucode` на `amd-ucode`.

Сгенерируй `fstab` и зайди в систему:

```bash
genfstab -U /mnt >> /mnt/etc/fstab
arch-chroot /mnt
```

### 2. Базовая настройка внутри `arch-chroot`

Часовой пояс, время, локали, имя хоста:

```bash
ln -sf /usr/share/zoneinfo/Asia/Aqtau /etc/localtime
hwclock --systohc

sed -i 's/^#en_US.UTF-8 UTF-8/en_US.UTF-8 UTF-8/' /etc/locale.gen
sed -i 's/^#ru_RU.UTF-8 UTF-8/ru_RU.UTF-8 UTF-8/' /etc/locale.gen
locale-gen
echo "LANG=en_US.UTF-8" > /etc/locale.conf

echo "arch" > /etc/hostname
```

Пароль root и создание пользователя (замени `user` на нужное имя):

```bash
passwd
useradd -m -G wheel -s /bin/bash user
passwd user
EDITOR=nano visudo
```

В `visudo` раскомментируй строку `%wheel ALL=(ALL:ALL) ALL`.

Включи сеть:

```bash
systemctl enable NetworkManager
```

### 3. Загрузчик (пример для `systemd-boot`, UEFI)

```bash
bootctl install
```

Создай `/boot/loader/loader.conf`:

```ini
default arch.conf
timeout 2
editor no
```

Узнай `PARTUUID` корневого раздела (`blkid -s PARTUUID -o value /dev/<корневой_раздел>`) и создай `/boot/loader/entries/arch.conf`:

```ini
title   Arch Linux
linux   /vmlinuz-linux
initrd  /intel-ucode.img
initrd  /initramfs-linux.img
options root=PARTUUID=<ТВОЙ_PARTUUID> rw quiet loglevel=3
```

Для AMD укажи `initrd /amd-ucode.img`.

Выйди из chroot и перезагрузись:

```bash
exit
umount -R /mnt
reboot
```

### 4. Развёртывание `my-arch` после первого входа

Войди под созданным пользователем, подключись к Wi-Fi (если нужно):

```bash
nmtui
```

Склонируй репозиторий и запусти установщик:

```bash
git clone https://github.com/abusasa/my-arch.git ~/my-arch
cd ~/my-arch
chmod +x install.sh
./install.sh
```

Если пакеты уже установлены и нужно только раскатить конфиги:

```bash
./install.sh --no-packages
```

После завершения перезагрузись:

```bash
sudo reboot
```

В SDDM выбери сессию **Hyprland** и войди в систему.

---

## Обои: куда класть и как менять

Все обои лежат в одной папке:

```text
~/Pictures/wallpapers/
```

Поддерживаются форматы `.jpg`, `.jpeg`, `.png`, `.webp`.

- **При запуске Hyprland** скрипт `wall-cycle` автоматически ставит следующие обои из `~/Pictures/wallpapers/`.
- **`Super + W`** - переключить на следующие обои по кругу.
- **Добавить и сразу применить картинку из терминала:**

```bash
setwall ~/Downloads/photo.jpg
```

Если просто скачать новые картинки и положить их в `~/Pictures/wallpapers/`, они сразу подхватятся по `Super + W` без перезагрузки.

---

## Основные горячие клавиши

Полный список в любой момент открывается по **`Super + Shift + /`**.

| Сочетание | Действие |
|---|---|
| `Super + Return` / `Super + Q` | Терминал (`kitty`) |
| `Super + R` / `Super + Space` | Лаунчер приложений (`fuzzel`) |
| `Super + B` | Браузер (`chromium`) |
| `Super + Shift + B` | Chromium инкогнито |
| `Super + E` | Файловый менеджер (`thunar`) |
| `Super + W` | Следующие обои |
| `Super + Shift + S` | Скриншот области (сохраняется в `~/Pictures/Screenshots` и в буфер, авточистка старше 7 дней) |
| `Super + Shift + V` | История буфера обмена (`cliphist`) |
| `Super + N` | Ночной свет (`hyprsunset` 4000K) |
| `Super + Alt + T` | Вкл/выкл тачпада вручную |
| `Super + Ё + Esc` | Заблокировать/разблокировать клавиатуру и тачпад |
| `Super + C` | Закрыть окно |
| `Super + F` | На весь экран |
| `Super + V` | Плавающий режим окна |
| `Super + Shift + Стрелки` | Переместить окно в слот (влево/вправо/вверх/вниз) |
| `Super + Ctrl + Стрелки` | Изменить размер окна |
| `Super + 1..9` | Переключить рабочий стол |
| `Super + Alt + L` | Заблокировать экран (`hyprlock`) |
| `Super + Escape` | Меню питания |
| `Alt + Shift` | Переключение раскладки (`us` / `ru`) |
