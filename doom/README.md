# Doom для MAXVI X10i

Порт **Doom** (linuxdoom-1.10 + патч fpdoom `EMBEDDED`) как обычного
ELF-приложения под загрузчик `loader_shell` (ABI v1.3). Собирается в
`build/phone/doom.elf`, запускается с microSD из меню лаунчера, читает
`doom1.wad` через файловый API загрузчика, рисует в прямой RGB565-фреймбуфер
и возвращает управление лаунчеру через `app_exit`.

## Лицензии

| Часть | Лицензия |
|---|---|
| `doom/doom_src/` — id-Software/DOOM `linuxdoom-1.10` | GPL-2.0 (`doom/LICENSE`) |
| Патч `fpdoom/doom.patch` (ilyakurdyukov/fpdoom, уже применён к `doom_src`) | Unlicense (public domain) |
| `doom/port/doomasm.S` (оптимизированные asm-процедуры fpdoom: FixedMul/Div, R_DrawColumn/Span/Fuzz) | Unlicense (public domain) |
| `doom/port/` — платформенный слой X10i | MIT |
| `tools/build_doom.py`, `tests/test_doom_elf.py`, эта документация | MIT |
| Итоговый `build/phone/doom.elf` | **GPL-2.0** (содержит движок Doom) |

## Что уже сделано

- `doom/doom_src/` — исходники linuxdoom-1.10 с применённым публичным
  патчем fpdoom (`EMBEDDED`, убраны X11/сеть/звук, заглушки `i_sound.c`/
  `s_sound.c`, сохранение/reload WAD-каталога с малым стеком, `I_ZoneBase`
  через `syscode.h`, `I_StartTic`/`I_FinishUpdate`/`I_SetPalette` через
  `sys_event`/`app_scr_update`/`app_pal_update`, `I_GetTime`/`I_WaitVBL`
  через `sys_timer_ms`/`sys_wait_ms`).
- `doom/port/` — свой платформенный слой под ABI загрузчика (без кода
  fpdoom для Spreadtrum SC6531).
- `tools/build_doom.py` — сборка `build/phone/doom.elf`.
- `tests/test_doom_elf.py` — проверка ELF загрузчиком (Unicorn).
- Подробности, управление, риски и что смотреть на телефоне:
  **[`docs/doom.md`](../docs/doom.md)**.

## Сборка

```powershell
$env:ARM_GCC = "C:\...\arm-none-eabi-gcc.exe"   # или PATH / xpack из комплекта
python tools\build_doom.py
python -m pytest -q                              # 20 тестов, включая validate doom.elf
```

Результат: `build/phone/doom.elf` (~237 КиБ, лимит ELF_BUF — 2 031 616 б),
`PT_LOAD` целиком в окне `0x00200000..0x002FFFFF`. Опции ориентации/репита
(`--rotate 0`, `--flip-x 1`, `--flip-y 1`, `--no-repeat`) — в `docs/doom.md`.

## Запуск

1. Взять **shareware** WAD `doom1.wad` (id Software; в репозиторий не входит,
   например из ссылки в README fpdoom: distro.ibiblio.org / archive.org).
2. Положить в **корень** microSD с именем `doom1.wad` (8.3, обязательно
   корень — движок ищет файл в текущем каталоге).
3. Положить `build/phone/doom.elf` на карту (корень или папка, имя `DOOM.ELF`).
4. Загрузить `loader_shell.bin`, выбрать `DOOM.ELF`, нажать `OK`.

Выход из игры: меню Doom → `QUIT GAME` (код возврата 0) или ошибка
`I_Error` (код -1, текст уходит в USB-лог). Подробная таблица клавиш и
ожидаемые строки лога — в `docs/doom.md`.

## Изменения в `doom/doom_src` относительно patched fpdoom

Всего три файла (проверяется `git diff` с исходным деревом):

1. `i_system.c` — в `#ifdef EMBEDDED` ветке `I_ZoneBase()` вызывает
   `x10i_zone_base(size)` из `doom/port/doom_platform.c` вместо
   `malloc`/`recalc_cache` (зона Doom — фиксированный PSRAM
   `0x00050000..0x001FFFFF`); там же косметически `#ifdef EMBEDDED` →
   `#if defined(EMBEDDED)` для `mb_used`.
2. `r_data.c` — `__stack_top` для `alloca_check` по умолчанию `0x00380000`
   (нижняя граница стека приложения `0x00380000..0x003C0000`; в fpdoom это
   было `0x40000000` для их растущего вверх стека) и обёрнут в `#ifndef`.
3. `w_wad.c` — локальная `strupr()` переименована в `w_wad_strupr()`, потому
   что newlib объявляет `strupr()` в `<string.h>` с другой сигнатурой.

Плюс окружение сборки: `-std=gnu99 -DEMBEDDED=2 -DNORMALUNIX -DLINUX
-DNORANGECHECKING`, шим `<values.h>` (`doom/port/values.h`), `syscode.h` и
`doomkey.h` из `doom/port/`. `i_main.c` не компилируется: его роль
(`myargc/myargv` + `D_DoomMain()`) выполняет `doom/port/doom_main.c`.

## Структура

```
doom/LICENSE            текст GPL-2.0 (id Software)
doom/README.md          этот файл
doom/doom_src/          linuxdoom-1.10 + fpdoom patch (+ 3 правки выше)
doom/port/
    syscode.h           хуки, которые ждёт патченный движок (EVENT_* и sys_*)
    doomkey.h           коды клавиш Doom (из fpdoom, Unlicense)
    values.h            шим <values.h> для newlib
    doom_port.h         внутренний интерфейс порта
    doom_main.c         app_main(ctx): проверка ABI, framebuf, argv, D_DoomMain()
    doom_sys.c          newlib-сисколы (_open/_read/_write/_lseek/_close/_fstat/
                        _isatty/_kill/_getpid/_exit/_sbrk)
    doom_platform.c     x10i_api, время, framebuffer_init, x10i_zone_base
    doom_video.c        палитра RGB565 и масштабирование 320x200 -> 240x320
    doom_input.c        матрица клавиатуры -> события Doom + автоповтор
```
