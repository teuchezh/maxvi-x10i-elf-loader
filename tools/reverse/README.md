# tools/reverse — статический реверс прошивки MAXVI X10i

MIT-лицензированные скрипты (без бинарников) для разбора официальной прошивки
MAXVI X10i v1.0 (MT6261D). Работают с `firmware/x10i_alice_decoded.bin`
(распакованный ALICE_2-образ, в git не входит) и с официальным файлом `ROM`.
Ничего не пишут на диск и не трогают телефон.

Подробности и результаты — в `docs/reverse/`:
- `docs/reverse/x10i-firmware-map.md` — карта прошивки, калибровка адресов;
- `docs/reverse/mre-vxp.md` — MRE/VXP;
- `docs/reverse/integration-options.md` — варианты интеграции и API.

Нужен Python 3.10+ и `capstone` (`pip install capstone`). Запускать из корня
репозитория или из этой папки (скрипты сами находят `firmware/` относительно
`tools/reverse/`).

## Ключевые адреса и правила перевода

| Что | Значение |
|---|---|
| `ALICE_BASE` (VA распакованного образа) | `0x1018A480` (`ALICE_2.base`; = XIP `0x10000000` + флеш-смещение `0x18A480`) |
| размер распакованного образа | `0x261400` (2 495 488 б), конец `0x103EB880` |
| `ALICE_2` в VIVA / флеше | VIVA `0x7EA94` / флеш `0x18A458` |
| VA ↔ offset | `VA = 0x1018A480 + offset`, `offset = VA - 0x1018A480` |
| цель BL/BLX из `0x0FF0B000..0x1000B5C4` | указатель на код ROM без rebase: `ROM_VA = значение + 0x100000` (окно ROM `0x1000B000..0x1010B5C4`, флеш `0xB000..0x10B5C4`) |
| `0x70xxxxxx` / `0xA0xxxxxx` | RAM / периферия (как есть) |
| литералы `0xF0xxxxxx` | не выяснено; ведут себя как указатели на RAM-данные (гипотеза: `0x80000000 \| 0x70xxxxxx`) |

`alice.py` — общие константы, загрузка образа, `off2va`/`va2off`,
`resolve_va()`, `decode_bl()` (Thumb BL/BLX, сверено с capstone).

## Скрипты

| Скрипт | Назначение |
|---|---|
| `calibrate.py` | Пересчитывает доказательства базы `0x1018A480`: доля BL/BLX-целей-прологов, попадание «ROM-целей» в окно ROM при `+0x100000`, доля ADR, указывающих на начало строк (и контрольные сдвиги). Exit 0 — база подтверждена. |
| `disasm.py` | Дизассемблер Thumb (capstone) с аннотациями: ADR → адрес/строка, `ldr rX,[pc,#imm]` → слово литерала и куда оно ведёт, BL/BLX → исправленная цель (ALICE/ROM). `--func` (по умолчанию, до `pop {...,pc}`/`bx`), `--all`, `--rom` (открытая часть ROM). |
| `xrefs.py` | Поиск ссылок на VA / диапазон / строку: ADR (`add rX,pc`), LDR literal, LDR.W literal, MOVW, BL/BLX, сырые 4-байтные указатели. |
| `scan_strings.py` | Печать строк образа с offset/VA, фильтр по regex, контекст. |
| `rom_xrefs.py` | Xref внутри **открытой** части ROM (`0x1000B000..0x1005F000`) + поиск строк по всему ROM (`--strings`). |
| `thumb.py` | Вспомогательный модуль дизассемблирования/аннотаций (используется `disasm.py`). |

## Примеры

```powershell
python tools\reverse\calibrate.py

# строки про MRE/VXP
python tools\reverse\scan_strings.py -m "MRE|vxp|mre" -i

# кто ссылается на строку
python tools\reverse\xrefs.py "[MRE VERSION]:"

# дизассемблирование
python tools\reverse\disasm.py 0x103c4334              # дамп версий (ALICE)
python tools\reverse\disasm.py 0x103ca5f4              # заглушка "MRE version" -> 0
python tools\reverse\disasm.py 0x1027c908              # mre-таймер/трейс
python tools\reverse\disasm.py 0x1030ea34              # тип 0x8a -> "Mre\"
python tools\reverse\disasm.py 0x102696e0              # сборщик "MAXVI_X10i_V1.0_..."
python tools\reverse\disasm.py 0x1002e888 --rom        # LCD ST7789V ExitSleep/Display ON
python tools\reverse\disasm.py off=0x239eb4 -n 20      # по смещению в образе

# ROM
python tools\reverse\rom_xrefs.py "LCD_EnterSleep_ST7789V"
python tools\reverse\rom_xrefs.py 0x10100695           # строка "vxp" в MIME-таблице
python tools\reverse\rom_xrefs.py --strings "ST7789|plutommi"
```

## Известные ограничения

- `firmware/x10i_alice_decoded.bin` и `firmware/flash_original_4mb.bin` в git не
  входят (`.gitignore`); скрипты ожидают их на месте.
- Закрытая часть ROM (`ROM` file offsets `0xCC000..0xEC000` — туда ведут вызовы
  из ALICE) и `BPLGUInfo...` (контейнер `CATD` v5) не декодируются.
- `disasm.py` — линейный дизассемблер от указанного адреса (эвристика остановки
  на `pop {...,pc}`/`bx`); при старте с середины функции/из данных результат
  может быть бессмысленным — начинайте с адреса функции (см. вывод `xrefs.py`).
- В `xrefs.py` MOVW-эвристика грубая (ловит только MOVW, не пары MOVW/MOVT).
