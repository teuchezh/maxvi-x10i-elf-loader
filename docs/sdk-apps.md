# Демо-приложения SDK, ABI v1.1/v1.2 и файловый API

## ABI v1.2: прямой фреймбуфер и реальный файловый API

`MV_ABI_VERSION = 0x00010002`, `sizeof(mv_api_t) = 88`.

- `uint16_t *(*lcd_framebuffer)(mv_api_t *api)` (offset 84,
  `MV_API_FRAMEBUFFER_OFFSET`) — указатель на RGB565-фреймбуфер
  `240×320` (480 байт на строку, начало сверху-слева; в `loader_shell` это
  `0x003C0000`). Приложение может рисовать в него напрямую и затем звать
  `lcd_flush(api)`. Если платформа не предоставляет буфер — возвращается
  `NULL`.
- `loader_shell` теперь предоставляет приложению **настоящий файловый API**
  поверх `fat_ro` (read-only): `file_open()` принимает путь к файлу на
  microSD (8.3 или LFN, `"/DOOM1.WAD"` / `"EBOOK/TEXT.TXT"`), флаги — только
  `MV_OPEN_READ`; `file_read/file_seek/file_close` работают как ожидается,
  `file_write` возвращает `-1`. Одновременно открыт один файл (дескриптор 1);
  перед запуском каждого приложения состояние сбрасывается. Это открывает
  путь к чтению WAD-файлов Doom с карты.

## Как устроены ABI v1.1 (`lcd_flush`) и демо

## Что нового в ABI

`MV_ABI_VERSION` в v1.1 был `0x00010001`, `sizeof(mv_api_t) = 84` (в v1.2 — 88).

В конец таблицы `mv_api_t` (в v1.1) добавлена функция:

```c
void (*lcd_flush)(mv_api_t *api);   /* offset 80; MV_API_LCD_FLUSH_OFFSET */
```

- `lcd_fill_rect` / `lcd_draw_text` по-прежнему рисуют только в буфер кадра
  (быстро, без обращения к LCDIF);
- `lcd_flush(api)` выталкивает весь кадр 240×320 RGB565 на физический экран
  ST7789V (`lcd_x10i_flush_all()` на телефоне);
- платформенный хук `mv_platform_t::lcd_flush` необязателен: если он NULL,
  вызов безопасно игнорируется (как в старых тестовых платформах);
- `lcd_x10i` всё равно сбрасывает кадр после выхода приложения, так что
  приложения, которые рисуют один раз и завершаются, могут `lcd_flush` не звать.

Изменения затронули `loader/include/maxvi_abi.h`, `loader/include/mv_loader.h`,
`loader/src/mv_loader.c`, `loader/src/abi_check.c`, `loader/tests/fake_platform.c`,
`tools/stage2/loader_shell.c`, `tests/emu.py`, `tests/test_loader_emu.py`,
`sdk/examples/hello.c`.

## Сборка

```powershell
python tools\build_demo_apps.py
```

Выходы в `build/phone/`:

| Файл | Размер | Назначение |
|---|---|---|
| `keys.elf` | 2480 б (`0x9B0`) | тест клавиатуры: имя каждой нажатой клавиши, код, счётчик, история из 5 клавиш; `LSOFT` — выход |
| `paint.elf` | 1740 б (`0x6CC`) | рисование: стрелки двигают кисть (точка 5×5), `OK` — сменить цвет, `1..7` — выбрать цвет, `LSOFT` — очистить, `RSOFT` — выход |

Оба линкуются на `0x00200000` (окно приложений в PSRAM) компактным скриптом
`sdk/ld/app_compact.ld`. На карту копировать в корень с короткими именами
8.3: `KEYS.ELF` и `PAINT.ELF`.

## Управление на телефоне

Запуск через лаунчер (`loader_shell.bin`, см. README): в меню выбрать
`KEYS.ELF` или `PAINT.ELF` стрелками, нажать `OK`. Приложение работает, пока
не нажата указанная «выходная» клавиша; затем `mv_loader_exec` возвращает
управление, лаунчер снова рисует меню.

В USB-лог при этом печатается:

- `KEYS`: `[keys] <ИМЯ>` на каждую клавишу, `[keys] exit` на `LSOFT`;
- `PAINT`: `[paint] exit` на `RSOFT`.

## Тесты (Unicorn)

`tests/build.py` собирает `keys_arm` и `paint_arm` из `sdk/examples/keys.c` и
`paint.c`; `tests/test_loader_emu.py` гоняет их с одной нажатой клавишей
(`LSOFT` / `RSOFT`):

- `test_keys_demo_draws_and_exits_on_lsoft`: выход `0`, 1 вызов `lcd_flush`,
  синяя шапка в пикселе `(0,0)`, отладочная строка `[keys] exit\r\n`;
- `test_paint_demo_draws_and_exits_on_rsoft`: выход `0`, 1 вызов `lcd_flush`,
  белая точка кисти в `(120,160)`, фон в `(120,80)` чёрный;
- `test_run_hello_arm` дополнительно проверяет `api->lcd_flush != NULL` и
  `flush_count == 1`.

В эмуляторе счётчик вызовов `lcd_flush` хранится в поле `reserved` состояния
G_EMU и доступен как `emu_state()["flush_count"]`.

## Ограничения

- `lcd_flush` всегда выталкивает весь кадр (частичного flush нет); для
  интерактивной отрисовки на MT6261 этого достаточно, но каждый шаг `PAINT`
  стоит одного полного кадра.
- В меню уже есть файлы, но состояние `KEYS.ELF`/`PAINT.ELF` на реальном
  телефоне ещё не проверено — это следующий шаг пользователя.
