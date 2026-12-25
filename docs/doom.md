# Doom на MAXVI X10i

Портирование **Doom** (linuxdoom-1.10 + публичный патч fpdoom `EMBEDDED`)
как обычного ELF-приложения под загрузчик `loader_shell` (ABI v1.2).
Ничего в загрузчике, ABI и SDK не менялось: Doom использует уже готовые
`lcd_framebuffer`/`lcd_flush`, файловый API поверх FAT (read-only),
`millis`/`delay_ms`, `debug_write` и `app_exit`, а клавиатуру читает
напрямую из регистров матрицы (как `loader_shell`).

## Итоги сборки

```powershell
$env:ARM_GCC = "<...>\arm-none-eabi-gcc.exe"   # либо PATH, либо xpack из комплекта
python tools\build_doom.py
```

| Параметр | Значение |
|---|---|
| Файл | `build/phone/doom.elf` (stripped; рядом `doom.full.elf`, `doom.map`) |
| Размер ELF | **242 336 б** (~237 КиБ; лимит ELF_BUF 2 031 616 б) |
| `PT_LOAD` RX | `0x00200000..0x0021F087`, filesz=memsz=`0x1F087`, off=`0x78` |
| `PT_LOAD` RW | `0x0021F088..0x00296DBC`, filesz=`0x1C058`, memsz=`0x77D34` (BSS ≈ 368 КиБ, из них 160 КиБ — пул `_sbrk`) |
| Занято в окне 1 МиБ | 617 916 б (`0x00200000..0x00296DBC`), свободно 430 660 б |
| Точка входа | `_start` (Thumb, `sdk/crt0/crt0.S`) → `app_main(ctx)` |
| Проверка загрузчиком | `Emulator.validate(doom.elf) == 0` (`tests/test_doom_elf.py`) |
| `pytest -q` | 20 passed |

Линковка: `sdk/ld/app_compact.ld`, `-nostdlib -nostartfiles -Wl,-n
-Wl,--gc-sections`, newlib-nano (`-lc_nano -lm -lgcc`), без полухоста и
`nosys`: все сисколы определены в `doom/port/doom_sys.c` (проверяется
`nm` в скрипте сборки: нет неопределённых символов, `_sbrk` и др. — наши).
LTO не используется (и не нужен: объектники в `%TEMP%\x10i_doom_obj`, но
и без LTO кириллица в пути репозитория компилятору не мешает).

### Опции сборки

`python tools\build_doom.py [--rotate 1|0] [--flip-x 1] [--flip-y 1]
[--no-repeat] [--no-strip] [--keep-objs]`

- `--rotate` → `-DDOOM_ROTATE` (по умолчанию 1: поворот на 90°);
- `--flip-x`, `--flip-y` → `-DDOOM_FLIP_X`, `-DDOOM_FLIP_Y` (зеркалирование
  по горизонтальной/вертикальной оси экрана телефона);
- `--no-repeat` → `-DDOOM_KEY_REPEAT=0`.

## Лицензии

- Движок `doom/doom_src/` — id-Software/DOOM `linuxdoom-1.10`, **GPL-2.0**
  (`doom/LICENSE`).
- Патч `fpdoom/doom.patch` (ilyakurdyukov/fpdoom) — **Unlicense** (public
  domain), уже применён к `doom/doom_src`.
- Платформенный слой `doom/port/` — **MIT**.
- `tools/build_doom.py`, `tests/test_doom_elf.py`, `docs/doom.md` — MIT.
- **Итоговый `doom.elf` распространяется под GPL-2.0** (содержит движок
  Doom); при передаче бинарника прикладывайте исходники/ссылку на репозиторий.

## Что изменено в движке (`doom/doom_src`)

`doom/doom_src` — это `research/fpdoom_port/doom_src` (linuxdoom-1.10 +
`fpdoom/doom.patch`) плюс три минимальные правки:

1. **`i_system.c`** — `I_ZoneBase()` при `EMBEDDED` вызывает
   `x10i_zone_base(size)` из порта (фиксированная зона в PSRAM) вместо
   `malloc`/`recalc_cache`; `#ifdef EMBEDDED` для `mb_used` заменён на
   эквивалентный `#if defined(EMBEDDED)`.
2. **`r_data.c`** — `alloca_check` использует `__stack_top` = `0x00380000`
   (нижняя граница стека приложения; проверка считает `SP - (__stack_top +
   0x800)`, поэтому в fpdoom там стояло `0x40000000` — их стек растёт вверх).
   Обёрнуто в `#ifndef __stack_top`, значение можно переопределить `-D`.
3. **`w_wad.c`** — `strupr()` переименована в `w_wad_strupr()`: newlib
   объявляет `char *strupr(char *)` в `<string.h>`, конфликт с локальной
   `void strupr(char *)`.

`i_main.c` не компилируется (как и в fpdoom Makefile); его роль выполняет
`doom/port/doom_main.c` (`myargc=1`, `myargv={"doom",NULL}`, `D_DoomMain()`).

## Платформенный слой `doom/port/`

| Файл | Что делает |
|---|---|
| `doom_main.c` | `app_main(ctx)`: проверяет `magic/abi_version(>=1.2)/struct_size`, берёт `framebuf = api->lcd_framebuffer(api)` (NULL → сообщение в лог и `app_exit(-1)`), ставит `myargv`, пишет `doom: MAXVI X10i port, D_DoomMain...`, вызывает `D_DoomMain()` |
| `doom_sys.c` | newlib-сисколы: `_open` (только чтение → `api->file_open(..., MV_OPEN_READ)`; запись/создание → `-1`, `EROFS`), `_read` → `file_read`, `_lseek` → `file_seek`, `_close` → `file_close`, `_write` (fd 1/2 → `debug_write` в USB-лог; остальные fd → -1), `_fstat` (обычный файл, `S_IRUSR|...`, `st_size=0`), `_isatty`→0, `_kill`→-1, `_getpid`→1, `_exit(code)` → `api->app_exit(api, code)` (noreturn), `_sbrk` — bump-пул 160 КиБ в `.bss` для newlib `malloc` |
| `doom_platform.c` | глобал `x10i_api`, `framebuffer_init(size)` → `0x00010000`, `x10i_zone_base(&size)` → `0x00050000`, размер по умолчанию `0x001B0000` (1 769 472 б; поддержан `-mb`, зажат в `[0x40000, 0x1B0000]`, но лаунчер аргументов не передаёт, поэтому на практике всегда максимум), `recalc_cache` — заглушка, `sys_timer_ms` → `api->millis`, `sys_wait_ms` → `api->delay_ms` |
| `doom_video.c` | `uint16_t *framebuf` (extern для `i_video.c`), `pal565[256]`; `app_pal_update(pal, dest, gamma)` — RGB888→RGB565 с учётом `gamma[pal[i]]` (если таблица передана); `app_scr_update(src, dest)` — 320×200 индексов → 240×320 RGB565 + `api->lcd_flush(api)`; `sys_start()` — чёрный экран + flush; `sys_wait_refresh`/`sys_start_refresh` — пустые |
| `doom_input.c` | `sys_event(int *key)`: прямое чтение `KP_REG(1..5) = *(volatile uint32_t*)(0xA00D0000+4*n)` (бит 1 = нажата, active-low), сравнение с предыдущим состоянием; на фронт/спад кладёт `EVENT_KEYDOWN`/`EVENT_KEYUP` в очередь (64) и отдаёт по одному; `EVENT_END`, когда пусто; автоповтор стрелок |
| `syscode.h`, `doomkey.h`, `values.h` | заголовки, которые ищет патченный движок (`EVENT_*`, `sys_*`, `framebuffer_init`, коды клавиш Doom; шим `<values.h>` для newlib) |

### Дисплей и ориентация

Телефон — портретный ST7789V 240×320, Doom — 320×200. По умолчанию
(`DOOM_ROTATE=1, DOOM_FLIP_X=0, DOOM_FLIP_Y=0`):

```
dest(dx, dy) = palette[ src(sx = dy, sy = rot_ymap[dx]) ]
rot_ymap[dx] = dx * 5 / 6   (0..199)   dx=0..239, dy=0..319
```

то есть 320 пикселей исходной строки идут по вертикали экрана 1:1
(320 строк), а 200 строк исходника растягиваются на 240 пикселей по
ширине (nearest, коэффициент 6/5, таблица считается один раз — в горячем
цикле нет ни делений, ни умножений). `DOOM_FLIP_X` зеркалит по
горизонтали экрана (меняет порядок `dx` → `src_y`), `DOOM_FLIP_Y` — по
вертикали (`dy` → `src_x`). `DOOM_ROTATE=0` — без поворота: 320→240 по
ширине, 200→320 по высоте.

Если на телефоне картинка окажется перевёрнутой/зеркальной или нужна
другая ориентация — пересоберите с другими флагами, код менять не нужно:

```powershell
python tools\build_doom.py --rotate 1 --flip-x 1   # или --flip-y 1, или --rotate 0
```

Палитра обновляется в `I_SetPalette` (перед отрисовкой кадра), кадр
отправляется в LCD в `I_FinishUpdate` (`app_scr_update` → `lcd_flush`).
В `I_InitGraphics` вызывается `sys_start()`: фреймбуфер очищается чёрным и
выталкивается один раз.

### Клавиатура

Используются те же регистры и карта, что подтверждены на телефоне для
`loader_shell` (`docs/sdk-apps.md`). `api->key_poll` не подходит (только
фронты нажатий, без отпускания/удержания), поэтому `sys_event()` сканирует
матрицу сам; при старте предыдущее состояние инициализируется текущим,
так что зажатая при запуске клавиша (например, `OK` из меню лаунчера)
события не даёт.

| Клавиша (MEM/бит) | Код Doom | Действие |
|---|---|---|
| UP (2/14), DOWN (3/4), LEFT (3/10), RIGHT (3/1) | `KEY_UPARROW/DOWNARROW/LEFTARROW/RIGHTARROW` | движение, меню; **автоповтор** |
| `2` (1/3), `4` (2/8), `6` (4/6), `5` (1/9) | те же стрелки | дублируют стрелки, **автоповтор** |
| OK (3/7) | `KEY_RCTRL` | огонь (fire) |
| LSOFT (4/12) | `KEY_ENTER` | use / подтверждение в меню |
| RSOFT (5/5) | `KEY_ESCAPE` | меню / назад; из меню Doom — выход |
| GREEN/CALL (5/2) | `KEY_RSHIFT` | вкл/выкл авто-бег (патч fpdoom в `I_StartTic`, пишет `AUTO RUN ON/OFF`) |
| `1` (2/2) | `','` | strafe влево |
| `3` (4/0) | `'.'` | strafe вправо |
| `8` (1/12) | `' '` | use |
| `7` (2/11) | `';'` | предыдущее оружие (патч fpdoom `I_CycleWeapon`) |
| `9` (4/9) | `'\''` | следующее оружие |
| `0` (1/0), `*` (1/15), `#` (3/13) | — | не смаплены, игнорируются |

**Автоповтор** (`DOOM_KEY_REPEAT=1` по умолчанию): только для стрелок и
`2/4/6/5` — при удержании первое нажатие сразу, затем каждые
`DOOM_KEY_REPEAT_MS=200` мс после `DOOM_KEY_REPEAT_DELAY_MS=400` мс
посылается повторный `KEYDOWN` без `KEYUP`. Для меню Doom это удобно, в
игре безвредно (движение там level-triggered через `gamekeydown[]`).
OK (огонь), LSOFT, RSOFT, GREEN, `1/3/7/8/9` не повторяются. Отключить:
`--no-repeat` или `-DDOOM_KEY_REPEAT=0`.

### Память (PSRAM 4 МиБ)

| Диапазон | Размер | Назначение |
|---|---|---|
| `0x00010000..0x0004E7FF` | 256 000 б | 4 экрана Doom (`screens[0..3]`, `framebuffer_init`) — мёртвый `ELF_BUF` загрузчика во время работы приложения |
| `0x0004E800..0x0004FFFF` | 6 КиБ | зазор |
| `0x00050000..0x001FFFFF` | 1 769 472 б | зона Doom (`x10i_zone_base`, по умолчанию вся) |
| `0x00200000..0x00296DBB` | 617 916 б | образ `doom.elf` (RX+RW+BSS, включая пул `_sbrk` 160 КиБ) |
| `0x00296DBC..0x002FFFFF` | 430 660 б | свободно в окне приложения (не используется) |
| `0x00380000..0x003BFFFF` | 256 КиБ | стек приложения (вершина `0x003C0000`), проверка `alloca_check` по нижней границе `0x00380000` |
| `0x003C0000..0x003E57FF` | 153 600 б | фреймбуфер LCD (240×320×2), владелец — загрузчик |

## Подготовка microSD и запуск на телефоне

1. **WAD**: нужен `doom1.wad` — shareware-версия Doom 1 (id Software,
   ~4.2 МБ, в репозиторий не входит). Взять, например, по ссылке из
   README fpdoom (`http://distro.ibiblio.org/pub/linux/distributions/
   slitaz/sources/packages/d/doom1.wad`) или с archive.org (Doom shareware
   1.9). Файл должен называться **`doom1.wad`** и лежать в **корне** карты:
   `IdentifyVersion()` в патче fpdoom ищет `doom2f.wad`, `doom2.wad`,
   `plutonia.wad`, `tnt.wad`, `doomu.wad`, `doom.wad`, `doom1.wad` в
   текущем каталоге (root FAT) через `fopen`.
2. `build/phone/doom.elf` скопировать на карту (корень или папку; 8.3-имя
   вида `DOOM.ELF`, длинные имена загрузчик тоже понимает, но `DOOM.ELF`
   надёжнее).
3. Опционально: `default.cfg` в корне карты — Doom читает его до открытия
   WAD (`M_LoadDefaults`), так что настройки клавиш/громкости подхватятся.
   Сохранить настройки обратно игра не сможет (см. ограничения).
4. Запустить загрузчик и выбрать `DOOM.ELF`:

```powershell
python tools\ram_boot.py COM16 --stub tools\stubs\usb_loader_hi.bin ^
    --stage2 build\phone\loader_shell.bin --stage2-timeout 60
```

   В меню лаунчера: `UP/DOWN` — выбрать `DOOM.ELF`, `OK` — запуск.
   После выхода из Doom (меню → `QUIT GAME`) управление вернётся в меню
   лаунчера; в USB-логе будет `[stage2] mv_loader_exec rc = 0`.

## Что смотреть в USB-логе

`fprintf(stderr/stdout)` и `I_Error` уходят через `_write` → `api->debug_write`
в тот же USB-лог, что и сообщения лаунчера. Ожидаемая последовательность
при нормальном старте (вывод Doom идёт без буферизации, `setbuf(stdout,NULL)`):

```
doom: MAXVI X10i port, D_DoomMain...
DOOM Shareware Startup - v1.9
Z_Init: Init zone memory allocation daemon.
W_Init: Init WADfiles.
 adding doom1.wad
R_Init: Init DOOM refresh daemon ...
P_Init: Init Playloop state.
I_Init: Setting up machine state.
D_CheckNetGame: Checking network game status.
...
```

(окончание строки `R_Init: Init DOOM refresh daemon` — с точками; смотрите
по смыслу). После `D_CheckNetGame` вызывается `I_InitGraphics` (чёрный
экран + flush) и начинается титульный экран/демо.

Типичные проблемы и симптомы:

| В логе | Причина / что делать |
|---|---|
| `Error: W_InitFiles: no files found` | нет `doom1.wad` в корне карты или имя длиннее/другое (например `DOOM1.WAD` — ок, но `doom1(1).wad` — нет). Скопировать в корень с именем `doom1.wad`. |
| `Error: Wad file ... doesn't have IWAD or PWAD id` | битый/не тот файл; скачать shareware `doom1.wad` заново. |
| `doom: ABI has no lcd framebuffer/flush` | загрузчик старше ABI v1.2 — пересобрать `loader_shell.bin`. |
| `Error: Z_Malloc: failed on allocation of N bytes` | не хватило зоны 1.6875 МиБ (см. ограничения). |
| `Error: alloca: not enough stack` | сработала защита `alloca_check` (стек < запроса) — маловероятно, сообщить с числом. |
| тишина, экран чёрный | смотреть, на какой строке лог оборвался; при зависании — `I_Error` не успел/исключение (hard fault) в новой части. |
| после `QUIT GAME` rc = `-1` / `-N` | `I_Error` (текст `Error: ...` выше в логе) либо ошибка загрузчика. |

Коды возврата: `0` — штатный выход (`I_Quit` → `exit(0)` → `_exit(0)` →
`api->app_exit(api, 0)`), `-1` — `I_Error` (текст `Error: ...` уже в логе) или
ошибка инициализации порта. `exit()` newlib вызывает наш `_exit` ровно один
раз (проверено: символ `_exit` в образе — наш, из `doom_sys.c`).

## Ограничения и известные риски

- **Звука нет**: `i_sound.c`/`s_sound.c` в патче fpdoom — пустые заглушки.
- **Зона всего 1.6875 МиБ** (`0x50000..0x1FFFFF`): в fpdoom на 4 МиБ
  телефонах `mb_used=3` (3 МиБ). Shareware-уровни и титульный экран,
  скорее всего, помещаются (fpdoom-порт живёт на 3 МиБ с запасом), но
  большие уровни/текстуры могут упереться в `Z_Malloc`. Больше выделить
  нельзя: ниже — экраны Doom и зазор, выше `0x00200000` — окно приложения.
  Если увидите `Z_Malloc: failed on allocation of N bytes` — это первое,
  что стоит проверить/обсудить (варианты: уменьшить разрешение экранов
  Doom, ужать другие области — вне текущей задачи).
- **Скорость неизвестна** на MT6261D (ARM7EJ-S, 104 МГц): программная
  палитра+масштаб 76 800 пикселей на кадр, каждый кадр — полный flush
  240×320 по последовательному SPI; 35 Гц тиков Doom, рендер `-Oz` Thumb-1
  без ассемблерных оптимизаций fpdoom. Ожидайте заметно меньше 35 FPS;
  таймерная логика при этом корректна (`I_GetTime` по `millis`).
  Ускорение — отдельная задача (ASM-рутины fpdoom, оптимизация
  `app_scr_update`).
- **WAD только shareware `doom1.wad`** (Doom 1). `IdentifyVersion` в патче
  fpdoom также распознаёт `doom.wad`/`doom2.wad`/`doomu.wad`/`tnt`/`plutonia`
  и др., но они больше по размеру (DOOM2/Ultimate ~14 МБ, registered ~11 МБ)
  и в зону 1.6875 МиБ и по времени загрузки с SD, вероятно, не уложатся;
  не проверялось.
- **Сохранения и `default.cfg` не пишутся**: FAT read-only, `_open` с
  записью возвращает `-1`; `M_SaveDefaults` молча завершается (`fopen`→NULL),
  сохранение игры в меню Doom не работает. Чтение `default.cfg` из корня
  карты работает (открывается до WAD).
- **Один открытый файл**: загрузчик держит один дескриптор (1). Doom
  открывает `doom1.wad` и держит его всю сессию; поэтому никакие другие
  файлы с карты во время игры не откроются (для shareware это не нужно;
  `default.cfg` читается до WAD).
- **Нет выхода из игры по аппаратной клавише**: только меню Doom → `QUIT
  GAME` (`OK`/`UP`/`DOWN`/`LSOFT` в меню). Красная кнопка питания/сброса —
  отдельная линия, не в матрице; при зависании — перезагрузка/передёрнуть
  батарею/выход по таймауту загрузчика (как обычно).
- **`-mb`, `-fast` и прочие аргументы** не передаются: `myargv={"doom"}`.
  `x10i_zone_base` умеет `-mb`, но из лаунчера он недостижим (всегда
  максимум зоны).
- Ориентация по умолчанию может не совпасть с ожидаемой — пересобрать с
  `--rotate/--flip-x/--flip-y` (см. выше), это первое, что стоит проверить
  на телефоне вместе с клавиатурой.
- `tests/test_doom_elf.py` не запускает Doom: встроенный буфер образа в
  `tests/emu.py` — 128 КиБ (меньше 242 КиБ ELF), поэтому тест валидирует
  ELF через собственный буфер в Unicorn. Полноценный прогон требует
  `doom1.wad` и PSRAM-адресов телефона.

## Что проверить пользователю на телефоне

1. Скопировать `doom1.wad` в корень карты и `doom.elf` как `DOOM.ELF`;
   запустить `loader_shell.bin`, выбрать `DOOM.ELF`, `OK`.
2. Убедиться по USB-логу, что прошли `V_Init`/`Z_Init`/`W_Init`/`R_Init`
   и появился титульный экран (или демо-ролик) — картинка не чёрная.
3. Ориентация/зеркальность: если Doom «на боку» не в ту сторону или
   зеркален — сообщить, что именно, и пересобрать с `--flip-x`/`--flip-y`/
   `--rotate 0`.
4. Клавиатура: стрелки/`2 4 6 5` в меню, `OK` — вход/огонь, `LSOFT` —
   подтверждение/use, `RSOFT` — назад/`ESC`, зелёная — `AUTO RUN ON/OFF`,
   `1/3` — strafe, `7/9` — смена оружия, `8` — use.
5. Оценить скорость; попробовать пострелять/побегать, дойти до уровня
   (нагрузка на зону — `Z_Malloc` в логе), выйти через меню (`rc = 0`) и
   проверить возврат в меню лаунчера.
