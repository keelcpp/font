# TODO: Внутренний рефакторинг, эргономика метрик и функциональное развитие `keelcpp/font`

- **Статус**: Предложение (Backlog)
- **Базовая версия**: `keel_font 1.1.1` (`keel 1.3.0`)
- **Затронутые файлы**:
  - `include/keel/font.h`
  - `src/font.cpp` (с последующим разбиением на модули в `src/`)
  - `CMakeLists.txt`

---

## Часть 1. Архитектурный и кодовый рефакторинг

### 1.1. Инкапсуляция `RasterScratch` и группировка состояния `FontFace::State` (`include/keel/font.h`)
- **Проблема (`RasterScratch`)**: сейчас `struct RasterScratch` выставляет наружу 17 внутренних буферов (`segments`, `delta_buf`, `coverage_buf`, `bold_row_scratch`, `end_pts`, `flags`, `raw_x`, `raw_y`, `pts_x`, `pts_y`, `var_delta_x`, `var_delta_y`, `tuple_delta_x`, `tuple_delta_y`, `var_touched`, `var_point_indices`, `shared_point_indices`) и вложенный `struct Segment`. Потребителю нужны только конструкторы `RasterScratch(Allocator*)`, `allocator()` и `release()`.
- **Решение (`RasterScratch`)**: перевести `RasterScratch` в `class RasterScratch` (или скрыть поля в `private` с `friend class FontFace;`), оставив публичными только конструкторы, `allocator()` и `release()`.
- **Проблема (`FontFace`)**: сейчас в `FontFace` хранятся 59 отдельных полей `m_*`, которые приходится вручную перечислять в `FontFace(FontFace&&)`, `operator=(FontFace&&)` и `reset_moved_from()`.
- **Решение (`FontFace`)**: вынести все внутренние поля в приватную структуру `struct State { explicit State(Allocator* alloc) noexcept; ... };` внутри `FontFace`. Тогда move-конструктор и move-присваивание сводятся к перемещению `m_state`, перепривязке `m_state.data = m_state.owned_data.as_ref()` (если `!m_state.owned_data.empty()`) и сбросу `other.m_state = State(other.m_state.alloc)` — исключая риск забыть новое поле при добавлении `GSUB` или `COLR`.

### 1.2. Декомпозиция монолитного `src/font.cpp` (~4 170 строк) и выравнивание `snake_case`
- **Проблема**: весь движок шрифтов собран в единственном файле `src/font.cpp`, где сосуществуют 6 независимых подсистем и смешаны два исторических стиля именования локальных переменных (`camelCase` в строках 1–2800: `deltaBuf`, `sfntOffset`, `firstTouched`; `snake_case` в строках 2800–4171: `call_depth`, `bold_radius_px`).
- **Решение**: при сохранении единого публичного заголовка `include/keel/font.h` (и рабочей опции `KEEL_FONT_UNITY_BUILD`) разделить реализацию на компактные тематические единицы трансляции:
  - `src/font_internal.h` — внутренние помощники и константы;
  - `src/sfnt_cmap.cpp` — загрузка SFNT/TTC, `name`, `OS/2`, `post`, `cmap` (Format 0/4/6/12) + ASCII LUT;
  - `src/glyf_ttf.cpp` — извлечение контуров TrueType (`loca` / `glyf`, простые и составные глифы);
  - `src/cff_otf.cpp` — парсер OpenType `CFF ` и интерпретатор Type 2 Charstring;
  - `src/variations.cpp` — Variable Fonts (`fvar`, `avar`, `gvar` + IUP, `HVAR`);
  - `src/gpos_kern.cpp` — кернинг `kern` (Format 0) и OpenType `GPOS` PairPos (Format 1/2);
  - `src/rasterize_hint.cpp` — blue-zone автохинтинг, stem snapping, адаптивное спрямление кривых Безье, аналитический scanline AA и 5-tap LCD-фильтр;
  одновременно приведя все локальные переменные и внутренние функции к единому `snake_case`.

### 1.3. Явная обработка больших глифов в `FontFace::rasterize`
- **Проблема**: сейчас в `FontFace::rasterize` при `pixel_w > 1024 || pixel_h > 1024` функция молча возвращает `Error::ok()` с `out.empty = true`, из-за чего неотличимы пробельный глиф и переполнение размера растра (например, при большом зуме на холсте/диаграмме).
- **Решение**:
  1. Поднять предел безопасности растра по умолчанию до `4096 × 4096` (или добавить поле `u16 max_bitmap_extent{4096}` в `RasterOptions`).
  2. При превышении предела возвращать `Error{ErrorCode::OutOfRange}`, чтобы вызывающий код мог переключиться на векторный рендер через `extract_outline`.

---

## Часть 2. Мелкие улучшения публичного API (100% аддитивно)

### 2.1. Масштабированные вертикальные метрики строки (`ScaledFontMetrics`)
Чтобы GUI-потребителям не пересчитывать вручную перевод из font units в пиксели и округление межстрочного интервала под выбранный режим `Hinting`, добавить структуру и метод:

```cpp
struct ScaledFontMetrics {
    f32 ascender_px{0.0f};            ///< Надбазовая высота (> 0)
    f32 descender_px{0.0f};           ///< Подбазовая глубина (< 0)
    f32 line_gap_px{0.0f};            ///< Межстрочный зазор (>= 0)
    f32 line_height_px{0.0f};         ///< Итоговый шаг строки (с учётом hinting)
    f32 cap_height_px{0.0f};          ///< Высота прописных ('H')
    f32 x_height_px{0.0f};            ///< Высота строчных ('x')
    f32 underline_pos_px{0.0f};       ///< Смещение подчёркивания относительно базовой линии
    f32 underline_thickness_px{0.0f}; ///< Толщина линии подчёркивания
    f32 strikeout_pos_px{0.0f};       ///< Смещение зачёркивания относительно базовой линии
    f32 strikeout_size_px{0.0f};      ///< Толщина линии зачёркивания
};

[[nodiscard]] ScaledFontMetrics scaled_metrics(f32 font_size_px,
                                               Hinting hinting = Hinting::Light) const noexcept;
```

---

## Часть 3. Функциональный бэклог потребителя (`K-08`, GuiKit)

1. **Базовые подстановки OpenType `GSUB`**:
   - Поддержка `SingleSubst` (LookupType 1, Format 1/2) и `LigatureSubst` (LookupType 4, Format 1) для стандартных фич `liga`, `clig`, `calt` (лигатуры `fi`, `fl`, `ffi` и базовый shaping без внешних зависимостей).
2. **Цветные глифы / Emoji**:
   - Многослойные векторные цветные глифы **`COLR` v0 + `CPAL`** (компактно ложатся поверх уже готового векторного растеризатора `FontFace::rasterize` и покрывают системные UI emoji на Windows / кроссплатформенных сборках).
   - Опционально растровые таблицы **`CBDT` / `CBLC`** (или `sbix`) при подключении декодера PNG либо минимального встроенного декодера срезов.
