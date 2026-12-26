# MAXVI X10i ELF Loader

Репозиторий: https://github.com/teuchezh/maxvi-x10i-elf-loader

Исследовательский проект: возможность запускать собственные нативные
ARM-приложения (ELF32, ARMv5) на кнопочном телефоне **MAXVI X10i** (MediaTek
MT6261D, ARM7EJ-S, 4 МиБ флеш, 4 МиБ PSRAM) с сохранением штатной прошивки,
звонков и SMS.

> Статус: **работает на реальном телефоне** — загрузчик исполняется из
> on-chip SRAM, поднимает PLL/PSRAM (4 МиБ), реальный LCD ST7789V и
> клавиатуру, читает microSD (FAT32 read-only), показывает экранное меню
> `*.ELF` и запускает выбранное приложение через `mv_loader_exec`;
> приложение рисует в реальный экран, читает клавиатуру и возвращает
> управление в меню. Флеш-память не изменяется; интеграция в штатную ОС —
> следующий большой этап.

## Что уже работает (проверено на телефоне)

| Этап | Инструмент | Результат |
|---|---|---|
| Официальная прошивка | `firmware/README.md` | `MAXVI_X10i_V1.0_07032024.rar` получен через сервис MAXVI по IMEI |
| Полный дамп 4 МиБ | `tools/dump_flash.py` | `firmware/flash_original_4mb.bin`, SHA-256 `f5a76561…32d53af`; 100 % совпадение ROM/VIVA/bootloader'ов с официальными файлами (`docs/backup.md`) |
| Чтение/запись RAM через BootROM | `tools/ram_boot.py` | `send_da` (0xD7) + `jump` (0xD5); код исполняется в SRAM с `0x70009000` |
| Доказательство исполнения | `tools/stubs/reset_probe.bin` | заглушка сделала мягкий сброс → телефон загрузился в штатную прошивку |
| Вывод из RAM через BootROM | `usb_loader_fernly.bin` + `--stage2` | `Fernvale bootloader … >`, вторая ступень в `0x70006000` |
| **ELF-загрузчик на телефоне** | `build/phone/stage2_app.bin` | `mv_loader_exec rc = 42`, `Hello X10i ELF!`, все сервисы ABI отработали, телефон сам перезагрузился |
| **PSRAM + реальный LCD + клавиатура** | `build/phone/loader_shell.bin` | 4 МиБ PSRAM, ST7789V 240×320 (4-wire, pins 45..49), 20 клавиш (`MEM1..5`, карта подтверждена на экране), меню/подсветка/сброс кадра |
| **microSD + FAT read-only** | `tools/stubs/sdlist.bin`, `loader_shell.bin` | SDSC/SDHC (CMD0/8/41/2/3/7/16/17), MBR + FAT16/32, каталоги/файлы, 8.3 + VFAT LFN (`long_name[64]`, поиск по длинному имени), список файлов и папок |
| **SD-лаунчер ELF** | `loader_shell.bin` + ELF на карте | меню на экране: папки (`OK` — войти, `RSOFT` — вверх) и `*.ELF`, длинные имена, прокрутка; `OK` — запуск ELF с microSD → возврат в меню; `LSOFT` — USB-режим |
| **Демо-приложения SDK** | `build/phone/keys.elf`, `paint.elf` | интерактивный тест клавиатуры (`KEYS.ELF`) и рисование (`PAINT.ELF`); ABI v1.2 (`lcd_flush`, `lcd_framebuffer`, реальный файловый API поверх `fat_ro`) |
| Тесты загрузчика на ПК | `pytest` (Unicorn ARM926) | 18 тестов: ARM/Thumb, ABI, heap, файлы, gfx, `lcd_flush`/`lcd_framebuffer`, демо-приложения, 30+ битых ELF, конфигурации; плюс `tools/test_fat_smoke.py` (FAT16/32 + LFN) |
| Реверс прошивки | `docs/reverse/`, `tools/reverse/` | карта прошивки, калибровка адресов ALICE, разбор MRE/VXP, кандидаты API |

## Запуск на телефоне

Нужны: телефон с зажатой зелёной кнопкой при подключении USB (BootROM-режим,
`VID 0E8D/PID 0003`, COM-порт), драйвер MediaTek VCOM, Python 3 + `pyserial`.

```powershell
# 1. Полный бэкап флеш-памяти (только чтение)
python tools\dump_flash.py COM16 firmware\flash_original_4mb.bin 0 0x400000

# 2. Демо: ELF-загрузчик + вшитое приложение hello (ARM)
python tools\build_phone_stage2.py
python tools\ram_boot.py COM16 --stub tools\stubs\usb_loader_fernly.bin --stage2 build\phone\stage2_app.bin
```

Ожидаемый вывод: баннер `Fernvale bootloader … >`, затем

```
[stage2] MAXVI X10i ELF loader demo, RAM 0x70006000
[stage2] embedded ELF: 1716 bytes, image base 0x7000A000
Hello X10i ELF!
[stage2] mv_loader_exec rc = 42 (app exit code)
[stage2] app_results: magic=1 data=1 bss_nonzero=0 heap=1 file=1 rect=1 delay=8
[stage2] display: fills=53 pixels=77004 hash=0x4D10427B
[stage2] bss canary=0x12345678, resetting phone in ~2 s...
```

Полезные команды и диагностика: `docs/ram-boot.md`, `docs/phone-bringup.md`.

## Тесты

```powershell
$env:ARM_GCC = "путь\к\arm-none-eabi-gcc.exe"   # или добавить в PATH
python -m pytest -q                                # 18 тестов, Unicorn ARM926
python tools\ram_boot.py --selftest                # протокол BootROM без телефона
```

`tests/build.py` собирает `build/tests/loader_emu.elf` и приложения SDK
(`hello_arm/thumb`, `exit_arm/thumb`, `raw_arm/thumb`, `keys_arm`, `paint_arm`);
`tests/emu.py` загружает их в Unicorn и вызывает функции загрузчика.

## Лаунчер на телефоне

```powershell
python tools\build_phone_stage2.py      # loader_shell.bin + hello_app.elf
python tools\build_demo_apps.py         # keys.elf + paint.elf
# скопировать на microSD (можно в корень или в подпапки; длинные имена поддерживаются)
python tools\ram_boot.py COM16 --stub tools\stubs\usb_loader_hi.bin --stage2 build\phone\loader_shell.bin --stage2-timeout 60
```

Управление в меню: `UP/DOWN` — выбор (список прокручивается), `OK` — войти в
папку или запустить `*.ELF`. Внутри папки **обе** софт-клавиши (`LSOFT` и
`RSOFT`) поднимают на уровень выше; в корне `LSOFT` — переход в USB-режим
(загрузка ELF с ПК). В списке показываются папки (`/` на конце) и `*.ELF`;
длинные имена (VFAT LFN) читаются и открываются, системные/скрытые папки не
показываются. Демо-приложения и ABI v1.2 — `docs/sdk-apps.md`.

## Структура репозитория

```
loader/          загрузчик ELF (MIT): include/mv_loader.h, maxvi_abi.h, src/*.c, *.S
sdk/             SDK приложений: crt0, linker scripts, examples/hello.c
tests/           сборка + Unicorn-тесты загрузчика
tools/           работа с телефоном: dump_flash, ram_boot, phone_probe, stubs/,
                 build_stubs.py, build_phone_stage2.py, stage2/, reverse/
docs/            backup.md, ram-boot.md, phone-bringup.md,
                 reverse/{x10i-firmware-map, mre-vxp, integration-options}.md
third_party/     fernly6261_stage1 (BSD-2), mtk_fw_tools (GPL, только инструмент)
firmware/        официальная прошивка, дампы, распакованный ALICE (в git не входит)
```

Лицензии: код `loader/`, `sdk/`, `tests/`, `tools/` — MIT, если не указано
иное; `tools/mtreader.py` — Unlicense; `third_party/fernly6261_stage1` —
BSD-2-Clause; `third_party/mtk_fw_tools` — GPL-3.0 (в загрузчик не линкуется).

## Ключевые технические факты

- **BootROM**: chip id `0x6261`, `hardware config 0xCB01`; команды `0xA0…`
  (handshake), `0xA2` (read16), `0xD1` (read32), `0xD2/0xD4` (write16/32),
  `0xD7` (send), `0xD5` (jump). `send_da` сохраняет **последний байт
  нагрузки как `byte ^ 0xFF`** — поэтому `ram_boot.py` добавляет 4 байта
  паддинга. Функции BootROM: `usb_uart_read 0xfff00b65`, `usb_uart_write
  0xfff00b7f`, `usb_uart_flush 0xfff01cb1` (Thumb).
- **Память**: SRAM `0x70000000..0x7000AFFF` (0x70000000..0x70006000 занята
  переменными BootROM/USB); окно флеша `0x10000000` (XIP), ALICE_2
  распаковывается в `0x1018A480..0x103EB880`; `0xA0510000=2` отображает
  флеш на `0x00000000` (доступность PSRAM после этого не исследована).
- **Раскладка демо в SRAM**: stage2 `0x70006000..0x700088xx` (+BSS),
  стек stage2 `0x70009000..0x70009FF0`, окно приложения
  `0x7000A000..0x7000A800`, куча `0x7000A800..0x7000AC00`, стек приложения
  `0x7000AC00..0x7000AFF0`.
- **Прошивка**: MRE-рантайма нет (`.vxp` только классифицируется как тип
  `0x8a`); таблица меню/лаунчер статически не найдены; `BPLGUInfo` —
  зашифрованный `CATD`; часть ROM (`0x100D7000..0x100F7000`) закрыта.

## Что дальше

1. **Порт Doom (FPDoom/linuxdoom)**: движок проверен на компилируемость под ARMv5TE; кирпичи готовы —
   реальный файловый API приложений (чтение WAD с microSD) и `lcd_framebuffer()` в ABI v1.2.
2. **Красная клавиша** (отдельная линия питания/сброса, не в матрице keypad).
3. **Интеграция в штатную ОС**: таблица меню/точек входа (динамический поиск
   в RAM или расшифровка CATD), запуск загрузчика из файлового менеджера,
   возврат в меню без перезагрузки.
