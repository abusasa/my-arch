# AGENTS.md - Инструкция для ИИ-агента по развёртыванию `my-arch`

Этот файл предназначен для ИИ-агентов (OpenCode, Claude Code, Antigravity, Codex и др.), которых пользователь просит установить и адаптировать эту конфигурацию Arch Linux + Hyprland под его конкретное железо.

Репозиторий намеренно не привязан к какой-то одной модели ноутбука: базовая установка универсальна, а всё специфичное для устройства целевого пользователя агент определяет сам на этапе диагностики и донастраивает локально.

## 1. Обязательная диагностика перед установкой

Перед любыми изменениями собери данные о целевой машине:

```bash
lscpu | grep -E "Vendor ID|Model name"
lspci -k | grep -A3 -E "VGA|3D|Network|Audio"
ls /sys/class/power_supply/ 2>/dev/null
cat /sys/power/mem_sleep 2>/dev/null
systemctl list-unit-files --state=enabled | grep -E "sddm|gdm|lightdm|ly|tlp|power-profiles|auto-cpufreq|NetworkManager"
```

## 2. Правила адаптации под конкретное устройство

1. **Бэкап существующих конфигов:** если это не чистая установка и уже есть `~/.config/hypr`, `~/.config/waybar`, `~/.config/kitty` или `/etc/tlp.d`, сначала сохрани их в `~/.config-backup-<дата>/` и спроси подтверждение перед перезаписью.
2. **CPU и GPU:**
   - Intel: `intel-ucode`, `intel-media-driver`, `vulkan-intel`, `thermald`.
   - AMD: `amd-ucode`, `vulkan-radeon`, `libva-mesa-driver`; убери `LIBVA_DRIVER_NAME=iHD` из `~/.config/hypr/hyprland.lua` (или замени на `radeonsi`).
   - NVIDIA: предупреди пользователя, что потребуются `nvidia-open` (или `nvidia-open-lts`), `nvidia_drm.modeset=1` в параметрах ядра и переменные окружения Hyprland под NVIDIA; `intel-media-driver` для дискретной NVIDIA не нужен.
3. **Ноутбук vs стационарный ПК:**
   - Если в `/sys/class/power_supply/` нет `BAT*` (стационарный ПК), не включай `tlp`, `tlp-pd` и `hypr-power-watch`, убери модули `battery` и `power-profiles-daemon` из `~/.config/waybar/config.jsonc`.
   - Если это ноутбук, `install.sh` сам поставит `system/etc/tlp.d/00-laptop-power.conf` и включит `tlp` + `tlp-pd`.
4. **Лимит зарядки батареи (опционально, под конкретный ноутбук):**
   - После установки `tlp` запусти `sudo tlp-stat -b` и проверь, поддерживает ли ноутбук порог зарядки (`charge_control_end_threshold` / `charge_control_start_threshold`).
   - Если поддерживается и пользователь хочет беречь батарею, создай `/etc/tlp.d/02-battery-care.conf` с `START_CHARGE_THRESH_BAT0` / `STOP_CHARGE_THRESH_BAT0=80` (если `tlp-stat -b` жалуется на конфликтный WMI-плагин, добавь его в `X_BC_PLUGIN_DENYLIST`).
5. **Wi-Fi энергосбережение:**
   - Проверь драйвер Wi-Fi из `lspci -k`. Если на батарее падает скорость или рвётся соединение (часто бывает на чипах Realtek `rtw89`/`rtw88`), создай `/etc/tlp.d/01-wifi.conf` с `WIFI_PWR_ON_PRF=off`, `WIFI_PWR_ON_BAL=off`, `WIFI_PWR_ON_SAV=off` и выполни `sudo tlp start`.
6. **Звук и щелчки динамиков:**
   - Если при включении `SOUND_POWER_SAVE` появляются щелчки или лаги микрофона/динамиков, создай `/etc/modprobe.d/alsa-power-save.conf` со строкой `options snd_hda_intel power_save=0 power_save_controller=N` и отключи `SOUND_POWER_SAVE` в `/etc/tlp.d/`.
7. **Глубокий сон (`deep` S3):**
   - `install.sh` ставит `/etc/tmpfiles.d/mem-sleep.conf` только если в `/sys/power/mem_sleep` есть `deep`. Если ноутбук поддерживает только `[s2idle]`, не форсируй `deep`.
8. **Тачпад и экран конкретного ноутбука:**
   - Тачпад определяется автоматически в `hyprland.lua`, а `local/bin/touchpad-typing-guard` отключает его на 1 секунду во время печати (требуется группа `input` - `install.sh` добавляет пользователя автоматически, вступает в силу после перезагрузки/перелогина).
   - Если автоопределение не подхватило тачпад на редком ноутбуке, посмотри имя устройства в `hyprctl devices` и задай `_G.TOUCHPAD_DEVICES = { "имя-устройства" }` в `~/.config/hypr/local.lua`.
   - Все прочие настройки под конкретное устройство (масштаб/герцовка экрана, чувствительность тачпада) пиши в `~/.config/hypr/local.lua` - он автоматически подгружается через `pcall(dofile, ...)` в конце `hyprland.lua`.
9. **Конфликты сервисов:**
   - Дисплейный менеджер: если уже включён `gdm`, `lightdm` или `ly`, спроси пользователя, переключаться ли на `sddm`.
   - Демоны питания: `tlp` + `tlp-pd` конфликтуют с `power-profiles-daemon` и `auto-cpufreq` - отключи их перед включением TLP.

## 3. Порядок установки

### Сценарий A: Установка с нуля (Arch Live ISO)

Следуй разделам 1-3 из `README.md`:
1. Разметка и форматирование диска (только после явного подтверждения диска пользователем).
2. `pacstrap` с пакетами из `packages/pacstrap.txt` + нужный microcode (`intel-ucode` или `amd-ucode`).
3. `genfstab`, `arch-chroot`, часовой пояс, локали (`en_US.UTF-8`, `ru_RU.UTF-8`), пользователь в группе `wheel`, `NetworkManager`, загрузчик (`systemd-boot` или `GRUB`).
4. Перезагрузка в установленную систему и вход под обычным пользователем.

### Сценарий B: Развёртывание оболочки в установленном Arch

Запускай `install.sh` **только от обычного пользователя** (не `root` - внутри используется `sudo` и сборка `yay` через `makepkg`):

```bash
./install.sh
```

Флаг `--no-packages` позволяет пропустить `pacman`/AUR и разложить только конфиги, скрипты, обои и сервисы.

## 4. Технические нюансы и частые грабли

- **Подстановка `__HOME__` в Waybar:** GTK CSS `url(...)` и пути `image#` в `config.jsonc` не раскрывают `$HOME` и `~`. В репозитории используется маркер `__HOME__`, который `install.sh` заменяет на абсолютный путь `$HOME`. При ручном копировании делай `sed "s|__HOME__|$HOME|g"` для `config.jsonc`, `style.css` и `pins.json`.
- **Маркеры `/* PINS_START */` и `/* PINS_END */` в `waybar/style.css`:** не удаляй их - скрипт `local/bin/waybar-pins` переписывает CSS закреплённых иконок строго между ними.
- **Перезагрузка Hyprland 0.57.x:** конфиг `config/hypr/hyprland.lua` использует Lua API Hyprland (`hl.config`, `hl.layout.register`, `hl.bind`). На Hyprland 0.57.x вызов `hyprctl reload` при запущенных Chromium/Electron-приложениях может уронить Wayland-клиенты. Применяй мелкие правки через `hyprctl keyword` или предупреждай пользователя перед перезапуском сессии.
- **Сборка `waybar-audio-mixer`:** исходник лежит в `local/src/waybar-audio-mixer/main.c`. Для компиляции нужны `gcc`, `pkg-config`, `gtk3`, `gtk-layer-shell`, `libpulse`:
  ```bash
  gcc -O2 ~/.local/src/waybar-audio-mixer/main.c \
    -o ~/.local/bin/waybar-audio-mixer \
    $(pkg-config --cflags --libs gtk+-3.0 gtk-layer-shell-0 libpulse libpulse-mainloop-glib) -lm
  ```
- **Обои (`wall-cycle` и `setwall`):**
  - Папка обоев: `~/Pictures/wallpapers/` (форматы `.jpg`, `.jpeg`, `.png`, `.webp`).
  - `install.sh` копирует туда 6 обоев из `wallpapers/`.
  - Чтобы добавить и сразу применить свои обои: `setwall /путь/к/файлу.jpg` или просто положить файл в `~/Pictures/wallpapers/` и нажать `Super + W`.
- **Экран блокировки (`hyprlock`):** в `config/hypr/hyprlock.conf` включены `ignore_empty_input = true`, вывод `$PAMFAIL ($ATTEMPTS)` и индикатор раскладки `$LAYOUT[US,RU]`, а в `hyprland.lua` включён `numlock_by_default = true`. Не заменяй `fail_text` на статическую строку, чтобы при блокировке `pam_faillock` пользователь видел реальную причину.

## 5. Чеклист проверки после установки

После выполнения `install.sh` обязательно проверь:

```bash
# Синтаксис Hyprland Lua и Waybar JSON
luac -p ~/.config/hypr/hyprland.lua
python3 -c 'import json; json.load(open("'"$HOME"'/.config/waybar/config.jsonc")); json.load(open("'"$HOME"'/.config/waybar/pins.json"))'

# Нет незаменённых плейсхолдеров __HOME__
! grep -rn "__HOME__" ~/.config/waybar/

# Скомпилирован микшер, скрипты исполняемые, обои на месте
test -x ~/.local/bin/waybar-audio-mixer
test -x ~/.local/bin/wall-cycle
ls -1 ~/Pictures/wallpapers/

# Включённые сервисы и аппаратное декодирование видео
systemctl is-enabled NetworkManager sddm earlyoom
vainfo 2>/dev/null | grep -E "VAProfile(H264|VP9|AV1)" | head -n 10
```

После проверок сообщи пользователю, что именно было адаптировано под его устройство (CPU/GPU, ноутбук/ПК, порог заряда, тачпад/экран), и предложи перезагрузку (`sudo reboot`).
