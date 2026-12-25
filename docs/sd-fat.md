# SD + FAT16/32 (read-only) для MAXVI X10i

Переиспользуемый read-only драйвер microSD (MSDC0/SD1 `0xA0130000`, MT6261D) и
FAT16/FAT32 для RAM-загрузчика, плюс тестовая stage2 `sdlist`, которая
монтирует карту и печатает список файлов в USB. Карта только читается: в коде
нет ни одной команды записи на карту. На реальном телефоне проверено только
низкоуровневое чтение (`sdtest.bin`, 25.12.2026); `sdlist.bin` на телефоне ещё
не запускался.

## Файлы

| Файл | Что это |
|---|---|
| `tools/stage2/sd_x10i.h`, `tools/stage2/sd_x10i.c` | драйвер SD: инициализация MSDC0 + `sd_init()`, `sd_read_sector()`, SDSC (побайтовая адресация) и SDHC/SDXC (блочная, по CCS из ACMD41) |
| `tools/stage2/fat_ro.h`, `tools/stage2/fat_ro.c` | read-only FAT16/FAT32: `fat_mount()`, `fat_list_dir()`, `fat_open()`, `fat_read()`, `fat_seek()` |
| `tools/stubs_src/sdlist.c` | тестовая stage2: PSRAM → `fat_mount()` → геометрия → список корня → чтение файла → список первого подкаталога → сброс |
| `tools/build_sdlist.py` | сборка `tools/stubs/sdlist.bin` (автопоиск `arm-none-eabi-gcc`: `--gcc` / `$env:ARM_GCC` / PATH / xpack в `%TEMP%\opencode\tools`) |
| `tools/stubs/sdlist.bin` | готовый образ: 9879 байт (`0x2697`), `_ebss = 0x70008F0C`, свободно под стек 4324 байта до `0x70009FF0` |
| `tools/test_fat_smoke.py` | хост-тест логики FAT: компилирует настоящий `fat_ro.c` под ARM и исполняет его в Unicorn на синтетических образах FAT16/FAT32 (`pip install unicorn`, телефон не нужен) |
| `docs/sd-fat.md` | этот документ |

## API

### `sd_x10i.h`

```c
int sd_init(void);                           /* 0 = OK, <0 = SD_E_* */
int sd_read_sector(uint32_t lba, void *buf); /* 512 байт, 0 = OK, <0 = SD_E_* */
int sd_is_sdhc(void);                        /* 1 = SDHC/SDXC (блочная адресация) */
int sd_last_error(void);                     /* код последней ошибки */
```

- `sd_init()`: пины 31..36 → режим 1, clock gate `0xA0010324 |= 1<<3`, питание
  `VMC_CON0 (0xA07001C0) = 0x443` + ожидание бита 15, сброс/конфиг MSDC
  (`IOCON=0x012800C3`, `IOCON1=0x00022222`, `SDCCFG=0x50018200`, медленный клок
  `SCLK=80`), затем CMD0 ×2, CMD8 (`0x1AA`, до 3 попыток), ACMD41 (до 1000
  попыток, аргумент `0x40FF8000` для v2 / `0x00FF8000` для v1; CCS = бит 30 OCR),
  CMD2, CMD3, CMD7 (RCA<<16, ожидание снятия busy), CMD16(512) только для SDSC,
  переключение на быстрый клок `SCLK=4`. Последовательность и таймауты — те же,
  что в проверенном `tools/stubs_src/sdtest.c`; PLL драйвер не трогает (вызовите
  `hw_set_plls()` до `sd_init()`).
- `sd_read_sector()`: `CMD17`, аргумент `lba` (SDHC/SDXC) или `lba*512` (SDSC),
  128 слов из FIFO `SD_DAT`, распаковка в `buf`, проверка `DATSTA` (`DATTO`,
  `DATCRC`, `BLKDONE`). Безопасен для повторных вызовов.
- Команды драйвера: только CMD0, 8, 55, 41, 2, 3, 7, 16, 17. CMD16 меняет лишь
  длину блока в RAM карты у SDSC, данные на карту не пишутся.
- Коды ошибок (`SD_E_*`): `ARG`, `NOTINIT`, `CMD0`, `NOCARD` (ACMD41 не поднял
  бит 31), `CMD2`, `CMD3`, `CMD7`, `CMD16`, `CMD17`, `FIFO_TO`, `DAT_TO`,
  `DAT_CRC`, `BLK_TO`.

### `fat_ro.h`

```c
typedef struct {                 /* запись каталога 8.3 */
    char     name[13];           /* "NAME.EXT" (учтены NT-флаги нижнего регистра) */
    uint8_t  attr;               /* FAT_ATTR_* */
    uint32_t cluster;            /* первый кластер (0 у пустого файла) */
    uint32_t size;               /* размер файла, байт */
} fat_entry_t;

typedef int (*fat_dir_cb)(const fat_entry_t *e, void *user); /* 0 = дальше, !=0 = стоп */

int fat_mount(void);                         /* FAT_OK (0) или отрицательный код */
const fat_vol_t *fat_volume(void);           /* геометрия смонтированного тома */
int fat_last_detail(void);                   /* сырой код SD за FAT_E_SD / FAT_E_IO */
int fat_list_dir(const char *path, fat_dir_cb cb, void *user);
int fat_open(const char *path, fat_file_t *f);
int fat_read(fat_file_t *f, void *buf, uint32_t len);  /* прочитано байт, 0 = EOF, <0 ошибка */
int fat_seek(fat_file_t *f, uint32_t pos);
```

- `fat_mount()` сам вызывает `sd_init()`. Sector 0: если есть `0x55AA` и это
  похоже на BPB — том трактуется как superfloppy (`part_lba = 0`); иначе sector 0
  считается MBR и перебираются 4 записи раздела с типами `0x04/0x06/0x0E`
  (FAT16) и `0x0B/0x0C` (FAT32); берётся первый раздел, у которого boot-сектор
  с валидным BPB (битый кандидат пропускается). Числа раздела/геометрии нигде
  не захардкожены.
- Геометрия из BPB: `bytes/sector` (обязательно 512), `sectors/cluster`
  (степень двойки 1..128), `reserved`, число FAT (1–2), `root entries`,
  `total sectors` (16 или 32 бит), `fat_size` (16 или 32 бит), `root cluster`.
  Тип определяется по числу кластеров (спецификация Microsoft): `< 4085` —
  FAT12 (`FAT_E_FAT12`), `< 65525` — FAT16 (нужен `root_entries != 0`),
  иначе FAT32 (нужны `root_entries == 0`, `fat_size16 == 0`, `root_clus` в
  диапазоне). Вычисляются `fat_lba`, `root_lba`, `root_sectors`, `data_lba`,
  `clusters`, `clus_bytes`.
- `fat_list_dir()`: путь `""`, `"/"`, `"DIR"`, `"/DIR/SUB"`, `"DIR\\SUB"`,
  регистр не важен, 8.3; ходит по цепочкам кластеров каталогов (глубина любая),
  у FAT16 корень — фиксированная область. Пропускает удалённые (`0xE5`),
  LFN (`attr 0x0F`), метку тома (`attr & 0x08`), `.` и `..`; останавливается на
  `0x00`. Колбэк может вызывать `fat_open()/fat_read()/fat_seek()` (они не
  трогают буфер листинга), но **не** `fat_list_dir()` — буфер листинга общий.
- `fat_open()`: `FILE.TXT`, `/DIR/FILE.TXT`, `DIR\\SUB\\FILE.BIN`; каталог →
  `FAT_E_ISDIR`, отсутствие → `FAT_E_NOTFOUND`, компонент длиннее 12 символов
  (LFN) → `FAT_E_NOTFOUND`, файл вместо каталога в середине пути → `FAT_E_NOTDIR`.
- `fat_read()`: последовательное чтение с текущей позиции, обрезается по
  `size`; при ошибке после частично прочитанных байт возвращает их количество.
  `fat_seek()` — произвольная позиция 0..size (позиция больше size ведёт себя
  как EOF); переход вперёд идёт по цепочке FAT, назад — с начала файла.
- Коды ошибок (`FAT_E_*`): `ARG`, `NOMNT`, `SD` (см. `fat_last_detail()`),
  `NOFS` (нет `0x55AA`/BPB в секторе 0), `NOPART` (в MBR нет читаемого
  FAT16/32 раздела), `BADBPB`, `FAT12`, `NOTFOUND`, `NOTDIR`, `ISDIR`, `IO`
  (битая цепочка/кластер вне тома/цикл каталога — обход ограничен бюджетом
  секторов).

## Раскладка буферов и памяти

Буферы — фиксированные адреса в PSRAM, без `malloc`; `SD_BUF_BASE` можно
переопределить `-DSD_BUF_BASE=...` (нужно 2 КиБ, выровненных на 4, доступных на
момент вызовов `sd_*`/`fat_*`):

| Адрес | Размер | Владелец | Назначение |
|---|---|---|---|
| `0x00010000` (`SD_BUF_BOUNCE`) | 512 | `sd_x10i.c` | приём 128 слов из FIFO `SD_DAT` перед распаковкой в `buf` |
| `0x00010200` (`SD_BUF_FAT`) | 512 | `fat_ro.c` | кэш одного сектора FAT |
| `0x00010400` (`SD_BUF_DIR`) | 512 | `fat_ro.c` | сектор каталога, который перебирает `fat_list_dir()` |
| `0x00010600` (`SD_BUF_TMP`) | 512 | `fat_ro.c` | поиск в каталоге, чтение секторов данных файла |

Этот диапазон (`0x00010000..0x000107FF`) в `loader_shell` — начало буфера ELF
(`0x00010000..0x001FFFFF`); при интеграции в загрузчик драйвер нужно вызывать
до приёма ELF либо перенести `SD_BUF_BASE` (например, в свободный
`0x00000000..0x0000FFFF`). Фреймбуфер LCD (`0x003C0000..0x003E57FF`) не
затрагивается.

Статика в `.bss`/`.data` маленькая: геометрия тома + кэш-метаданные FAT
(~64 байта) и счётчики теста (~40 байт). Образ `sdlist.bin`: **9879 байт**
(`0x2697`) из лимита `0x2800` (10 КиБ), `_ebss = 0x70008F0C` (ниже
`0x70009000`), до `0x70009FF0` остаётся 4324 байта под стек. В образе нет
`__udivsi3`/`__aeabi_uidiv`: вся арифметика геометрии — сдвиги и умножения,
`out_dec()` в тесте считает делением вычитанием.

## Тест `sdlist.bin`

Сборка:

```powershell
python tools\build_sdlist.py
```

Запуск на телефоне (карта вставлена до запуска; хост читает вывод по ходу
работы):

```powershell
python tools\ram_boot.py COM16 --stub tools\stubs\usb_loader_hi.bin --stage2 tools\stubs\sdlist.bin --stage2-timeout 40
```

Что делает: `hw_set_plls(); hw_enable_psram();` → `fat_mount()` (внутри
`sd_init()`, при `FAT_E_SD` до 3 попыток с паузой ~0,2 с) → печать геометрии →
список корня (до 40 строк, формат
`[sdlist]  NAME.EXT     attr=0x20 clus=5 size=1500`, для каталогов
`attr=0x10 clus=6 <DIR>`) → выбор файла для демо-чтения: `TEST.TXT`, иначе
первый `*.TXT`, иначе первый `*.ELF`, иначе первый обычный файл → `fat_open` +
`fat_read` первых 64 байт: hex-дамп и текстовая строка → если в корне есть
каталог, список первых 12 записей первого подкаталога → `[sdlist] SD+FAT OK` →
пауза ~1 с → `*(0xA003001C) = 0x1209` (мягкий сброс).

Пример ожидаемого вывода (геометрия карты пользователя: MBR, раздел 0
FAT32 LBA = 238, 8 секторов/кластер, reserved 526, 2 FAT по 3833 сектора,
total 3932690, root cluster 2 → `fat_lba=764`, `data_lba=8430`,
`clusters=490562`):

```
[sdlist] MAXVI X10i SD + FAT read-only lister
[sdlist] hw_set_plls + hw_enable_psram (buffers @0x00010000) ...
[sdlist] fat_mount() (sd_init: pins 31..36, CMD0/8/41/2/3/7/16) ...
[sdlist] sd ok, CCS=0 (SDSC byte addressing)
[sdlist] vol: type=FAT32 part_lba=238 bytes/sec=512 sec/clus=8 reserved=526 fats=2
[sdlist]      total=3932690 fat_lba=764 fat_size=3833 root_lba=8430 root_clus=2
[sdlist]      data_lba=8430 clusters=490562 clus_bytes=4096
[sdlist] root directory (start clus 2):
[sdlist]  TEST.TXT     attr=0x20 clus=... size=...
...
[sdlist] read TEST.TXT size=... first=64:
[sdlist]   0000: .. .. ...
[sdlist]   text: "..."
[sdlist] subdir ...:
...
[sdlist] SD+FAT OK
[sdlist] resetting via 0xA003001C=0x1209 ...
```

Как читать ошибки (`[sdlist] FAIL rc=-N (...)`):

| `rc` | Причина | Что проверить |
|---|---|---|
| -1 | неверный аргумент | ошибка вызова в коде |
| -2 | том не смонтирован | — |
| -3 | ошибка SD, в скобках `sd_err=-K` | `K`: 3 — нет ответа на CMD0 (пины/clock gate/питание); 4 — ACMD41 не поднял бит 31 (нет карты/питание/контакты); 5..8 — CMD2/3/7/16; 9..13 — CMD17/FIFO/DAT TO/CRC/BLKDONE. Если `sdtest.bin` работает, а `sdlist` — нет, писать в `docs/reverse/input-sd.md` или сразу проверить, не мешает ли `hw_enable_psram()` |
| -4 | в секторе 0 нет `0x55AA` или BPB | карта не FAT / не читается сектор 0 |
| -5 | в MBR нет раздела FAT16/32 с валидным BPB | exFAT/NTFS/GPT/пустой MBR |
| -6 | BPB невалиден/неподдерживаем (bps ≠ 512, spc не степень 2, FAT32 с `root_entries≠0` и т.п.) | — |
| -7 | FAT12 | не поддерживается |
| -8/-9/-10 | путь не найден / не каталог / это каталог | имена только 8.3 |
| -11 | битая цепочка кластеров FAT | карту проверить `chkdsk` |

## Ограничения

- **Только чтение**: записи, создания, удаления, `fat_write` нет.
- **Только короткие имена 8.3** (с учётом NT-флагов нижнего регистра): LFN
  (`LongFileName.txt`) не отображаются и не открываются; в листинге LFN-записи
  просто пропускаются, файл виден под своим 8.3-алиасом (если он есть).
- **FAT12 не поддерживается** (возвращается `FAT_E_FAT12`); exFAT, NTFS, GPT,
  `bytes/sector != 512` — не поддерживаются.
- «`..`» в путях не поддерживается (`fat_list_dir`/`fat_open` вернут
  `FAT_E_NOTFOUND`), подстановочные символы (`*`, `?`) — тоже.
- Монтируется только первый найденный FAT-раздел MBR (логические разделы в
  расширенном разделе не разбираются).
- Один кэш сектора FAT; при чтении файла цепочка читается по одному сектору
  FAT на кластер (для лаунчера приемлемо, для больших ELF — просто больше
  чтений).
- Колбэк `fat_list_dir()` не должен вызывать `fat_list_dir()` повторно
  (общий `SD_BUF_DIR`).
- Нет проверки CRC/записи состояния карты, нет CMD13 (status) и повторных
  попыток на CMD17: ошибка чтения сектора возвращается вызывающему коду.

## Риски и что проверить на телефоне

1. **PSRAM + SD**: `sdtest` работал без `hw_enable_psram()`, `sdlist` включает
   PSRAM (буферы и весь дальнейший загрузчик живут в ней). `hw_enable_psram()`
   меняет EMI/PLL-делители, но не трогает регистры MSDC и PMU карты; `hw_set_plls()`
   вызывается непосредственно перед ним. Если SD перестанет отвечать именно
   после включения PSRAM (в выводе `SD attempt ... sd_err=-3/-4`), нужно будет
   либо переносить буферы в SRAM (`-DSD_BUF_BASE=...`), либо инициализировать
   карту до `hw_enable_psram()` — это выяснится по логу.
2. **Тайминги**: `wait_ms()`/`sleep_units()` — те же busy-wait, что в `sdtest`
   (200 единиц на мс при поднятых PLL). При другом клоке карта может не успеть
   — тогда увеличатся задержки ACMD41/CMD-ретраев.
3. **Карта пользователя — SDSC** (CCS=0): аргумент CMD17 = `lba*512`,
   вызывается CMD16(512). На SDHC/SDXC (CCS=1) — блочная адресация, CMD16 не
   нужен. Ветка SDHC на реальном телефоне не проверялась (в эмуляторе логика
   чтения LBA от CCS не зависит).
4. **Размер образа**: `sdlist.bin` = 9879 из 10240 байт; запас 361 байт, любые
   новые строки/функции в тесте могут потребовать оптимизации. Драйвер и FAT
   компилируются с `-ffunction-sections -fdata-sections -Wl,--gc-sections`.
5. **`tools/stubs/sdlist.bin`** пересобран; чужие файлы (`sdtest`, `loader_shell`,
   `lcd_x10i`, `ram_boot.py`, `build_stubs.py`, `build_phone_stage2.py`) не
   менялись.

## Хост-проверка логики FAT (без телефона)

```powershell
python tools\test_fat_smoke.py
```

Скрипт компилирует `tools/stage2/fat_ro.c` под ARMv5TE, подменяет SD-слой
маленькой обвязкой (образ диска в памяти) и исполняет настоящий машинный код в
эмуляторе Unicorn (нужен `pip install unicorn`). Проверяется: FAT16
(superfloppy) и FAT32 (MBR, раздел с LBA 63, корень с нестандартным
`root_clus=5`, цепочки каталогов из двух кластеров, файлы на 5 кластеров, файл
с кластером `0x10005` — старшее слово номера кластера), фильтрация LFN/меток/
удалённых/`.`/`..`, NT-флаги нижнего регистра, `fat_open`/`fat_read`/`fat_seek`
(включая переход через границу кластера, чтение назад, клип по размеру, EOF),
битые цепочки (0, самоссылка, цикл каталога) и все коды ошибок монтирования.
Последний прогон: **ALL SMOKE CHECKS PASSED**. Драйвер `sd_x10i.c` в эмуляторе
не проверяется — он проверен на телефоне в составе `sdtest.bin`.

## Интеграция в `loader_shell` (на будущее)

- Вызвать `hw_set_plls(); hw_enable_psram(); fat_mount();` до приёма ELF (либо
  перенести `SD_BUF_BASE` в `0x00000000..0x0000FFFF`, чтобы не пересекаться с
  буфером ELF `0x00010000..0x001FFFFF`).
- Хуки `p_file_open/p_file_read/p_file_seek/p_file_close` платформы
  (`loader/include/maxvi_abi.h`) реализуются через `fat_open/fat_read/fat_seek`;
  `p_file_write` всегда возвращает ошибку. `p_file_open` получает путь вида
  `/test.txt` — `fat_open` понимает ведущий `/` и регистр не важен (8.3).
