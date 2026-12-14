# WinWhisper — Privacy Policy

Applies to WinWhisper 1.1.x for Windows 10 and 11. Last updated: 2026-12-14.

WinWhisper is a portable dictation utility published by rcktsci. It has no servers of its own, no
accounts, no telemetry and no analytics. The only network destination it ever talks to is the
OpenAI-compatible Whisper endpoint the user enters in the settings.

**In one paragraph.** Audio is captured from the microphone only while dictation is running and is
sent to the endpoint configured in the settings. That endpoint defaults to a server on the same
machine (`http://127.0.0.1:8000/v1`), so nothing leaves the computer until the user points the app
somewhere else. Settings are kept in `%APPDATA%\WinWhisper`, the API key is stored as a Windows
DPAPI blob, and the author never receives the audio, the recognised text or the key.

## 1. What is accessed

- **Microphone audio** — only between the moment dictation starts and the moment it stops. No
  background recording, no wake word, no listening while idle.
- **Recognised text** — the response from the configured endpoint. It is typed into the field that
  has focus at the start of the dictation.
- **Settings entered by the user** — endpoint address, API key, model, language, prompt, glossary,
  audio format, voice-activity thresholds, hotkey, autostart flag, panel position.
- **Local diagnostics** — see §5. Written to disk, never uploaded.

Speech and recognised text can contain personal information. WinWhisper does not index, categorise
or aggregate it anywhere on the device.

## 2. What is stored on the device

| Data | Location |
|---|---|
| Settings (endpoint, model, language, prompt, glossary, VAD, hotkey, flags) | `%APPDATA%\WinWhisper\settings.ini` |
| API key | same file, `api_key_dpapi` — a DPAPI blob, never plain text |
| Panel position | same file, section `[panel]` |
| Debug log, when enabled | `%APPDATA%\WinWhisper\winwhisper.log` (+ one `.1` file) |
| Liveness marker, rewritten once a minute | `%APPDATA%\WinWhisper\alive.txt` |
| Minidump, only if the app crashed | `%APPDATA%\WinWhisper\crash.dmp` |
| Autostart | `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\WinWhisper` |
| "Disabled in Task Manager" mark | `HKCU\...\Explorer\StartupApproved\Run\WinWhisper` |
| Selftest / inject reports, only after `--selftest` or `--inject` | `%TEMP%\WinWhisper-selftest.txt`, `%TEMP%\WinWhisper-inject.txt` |

Nothing is written to `Program Files`, next to the executable, or anywhere else.

## 3. What is transmitted and to whom

For every detected speech segment the app sends one HTTP request:

```
POST {endpoint}/audio/transcriptions
Authorization: Bearer <your API key, if one is set>
Content-Type: multipart/form-data

file            the segment as M4A/AAC, or as WAV if that format is selected
model           the model name from the settings
language        the language from the settings, if set
prompt          style hint + glossary terms + the tail of the text already recognised
                in the current dictation (only while "prompt context" is on, on by default)
response_format json
temperature     0
```

The settings dialog also calls `GET {endpoint}/models` to fill the model list. There are no other
requests. WinWhisper does not contact rcktsci, does not check for updates, and does not report
crashes.

**Transport.** The app uses whatever scheme is in the endpoint: `https://` is encrypted with TLS,
plain `http://` is not, and a local endpoint normally uses `http://127.0.0.1`. If Windows has a proxy
configured, WinHTTP sends the request through it.

## 4. Responsibility for the endpoint

WinWhisper is a client. Where the audio goes is decided solely by the address in the settings.

- The **default** is `http://127.0.0.1:8000/v1` — a Whisper server on your own machine. With the
  default, no audio and no text leaves the computer.
- Typing a **remote** endpoint (a cloud provider, a colleague's server, a self-hosted box) is the
  explicit act of consent to send that audio and text there. Nothing is transmitted before that.
- The operator of that endpoint is a **separate data controller** with its own privacy policy and
  retention rules. The author has no relationship with it, cannot see what it stores, and cannot
  delete it. Questions about that copy go to that operator, not to rcktsci.
- Deleting the endpoint from the settings stops all transmission immediately.

## 5. Logging

Debug logging is **off by default**. It is switched on per user in the settings dialog.

When it is on, the app writes a plain-text log to `%APPDATA%\WinWhisper\winwhisper.log`. Because it
is meant for diagnosing dictation, it can contain **the recognised text and the prompt sent to the
endpoint**, along with technical events: audio device names, HTTP status codes, timings. The file is
capped at 2 MB and rotated into a single `winwhisper.log.1`.

The log is never uploaded anywhere. It leaves the machine only if the user attaches it to a bug
report by hand.

## 6. Retention and deletion

- **Audio** — exists only in memory while the segment is being processed. In M4A mode the encoder
  needs a file, so the segment appears for a few milliseconds as
  `%TEMP%\WinWhisper-upload.m4a` and is deleted on every exit path, including errors. Leftovers from
  a killed process are removed by the next encoding. WAV mode never touches the disk.
- **Recognised text** — not stored. It is typed into the focused field and, if debug logging is on,
  written to the log. There is no history inside the app.
- **Settings and key** — kept until deleted, so the app works after a restart.
- **Logs** — rotate automatically at 2 MB; delete the folder at any time.
- **Diagnostics** — `alive.txt`, `crash.dmp` and the `%TEMP%` reports exist for local troubleshooting
  and can be deleted at any time.
- **Server side** — the author keeps no copies, so there is nothing to request from the author.
  Retention at a remote endpoint is governed by that endpoint's operator.

**Full removal.** Quit WinWhisper, delete `%APPDATA%\WinWhisper`, and if autostart was on, run
`WinWhisper.exe --autostart=off`. Removing the portable executable alone does not remove these
files, because it was never installed as a package.

## 7. Credentials

The API key is encrypted with Windows DPAPI under the current user account and stored as a
base64 blob in `settings.ini`. It can only be decrypted by the same Windows profile on the same
machine, and it is held in memory only while the app runs. It is sent only in the `Authorization`
header of requests to the configured endpoint. It is never written to the log, never sent to the
author, and not needed at all for a local endpoint without authentication.

## 8. What the app does not do

No telemetry, no analytics, no advertising, no third-party SDKs, no accounts, no cloud storage, no
automatic updates, no crash or usage uploads.

Do not dictate content you would not be willing to send to the endpoint you configured.

## 9. Changes

This policy is versioned with the source code: every change is visible in the repository history of
`PRIVACY.md`. The date at the top is updated whenever the substance changes. If a future version
ever starts collecting data differently, the change will be described here before that version is
released.

## 10. Contact

Questions and corrections: [github.com/rcktsci/WinWhisper/issues](https://github.com/rcktsci/WinWhisper/issues).

---

# WinWhisper — политика конфиденциальности

Относится к WinWhisper 1.1.x для Windows 10 и 11. Обновлено: 14.12.2026.

WinWhisper — портативная утилита диктовки, которую публикует rcktsci. У неё нет собственных
серверов, учётных записей, телеметрии и аналитики. Единственный адрес, с которым приложение
общается по сети, — OpenAI-совместимый Whisper-эндпоинт, указанный пользователем в настройках.

**Одним абзацем.** Аудио записывается с микрофона только пока идёт диктовка и уходит на эндпоинт
из настроек. По умолчанию это сервер на этой же машине (`http://127.0.0.1:8000/v1`), то есть
с компьютера ничего не уходит, пока пользователь сам не укажет другой адрес. Настройки лежат в
`%APPDATA%\WinWhisper`, API-ключ хранится как DPAPI-блоб Windows, а автор не получает ни аудио,
ни распознанный текст, ни ключ.

## 1. К чему приложение обращается

- **Микрофон** — только между началом и концом диктовки. Никакой фоновой записи, слова-активатора
  и прослушивания в простое.
- **Распознанный текст** — ответ настроенного эндпоинта. Он вставляется в поле, которое было в
  фокусе на момент старта диктовки.
- **Настройки пользователя** — адрес эндпоинта, API-ключ, модель, язык, prompt, глоссарий, формат
  аудио, пороги детектора речи, хоткей, автозапуск, положение панели.
- **Локальная диагностика** — см. §5. Пишется на диск, никуда не отправляется.

Речь и распознанный текст могут содержать персональные данные. WinWhisper нигде на устройстве их
не индексирует, не классифицирует и не накапливает.

## 2. Что хранится на устройстве

| Данные | Где |
|---|---|
| Настройки (эндпоинт, модель, язык, prompt, глоссарий, VAD, хоткей, флаги) | `%APPDATA%\WinWhisper\settings.ini` |
| API-ключ | там же, `api_key_dpapi` — шифротекст DPAPI, не открытый текст |
| Положение панели | там же, секция `[panel]` |
| Отладочный журнал, если включён | `%APPDATA%\WinWhisper\winwhisper.log` (+ один файл `.1`) |
| Маркер жизни, переписывается раз в минуту | `%APPDATA%\WinWhisper\alive.txt` |
| Минидамп, только если приложение упало | `%APPDATA%\WinWhisper\crash.dmp` |
| Автозапуск | `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\WinWhisper` |
| Пометка «выключено в Диспетчере задач» | `HKCU\...\Explorer\StartupApproved\Run\WinWhisper` |
| Отчёты `--selftest` и `--inject` | `%TEMP%\WinWhisper-selftest.txt`, `%TEMP%\WinWhisper-inject.txt` |

В `Program Files`, рядом с exe и где-либо ещё приложение не пишет.

## 3. Что и кому передаётся

На каждый распознанный сегмент речи уходит один HTTP-запрос:

```
POST {эндпоинт}/audio/transcriptions
Authorization: Bearer <ваш API-ключ, если он задан>
Content-Type: multipart/form-data

file            сегмент в M4A/AAC либо в WAV, если выбран этот формат
model           модель из настроек
language        язык из настроек, если задан
prompt          подсказка стиля + термины глоссария + хвост уже распознанного
                текста текущей диктовки (только при включённом «prompt context»,
                по умолчанию включён)
response_format json
temperature     0
```

Диалог настроек дополнительно вызывает `GET {эндпоинт}/models`, чтобы заполнить список моделей.
Других запросов нет. WinWhisper не обращается к rcktsci, не проверяет обновления и не отправляет
отчёты о падениях.

**Транспорт.** Используется та схема, что указана в эндпоинте: `https://` шифруется TLS, обычный
`http://` — нет; локальный сервер обычно и живёт на `http://127.0.0.1`. Если в Windows настроен
прокси, WinHTTP отправит запрос через него.

## 4. Кто отвечает за эндпоинт

WinWhisper — клиент. Куда уходит аудио, решает только адрес в настройках.

- **По умолчанию** стоит `http://127.0.0.1:8000/v1` — Whisper-сервер на вашей же машине. С
  настройками по умолчанию ни аудио, ни текст не покидают компьютер.
- Ввод **удалённого** эндпоинта (облачный провайдер, чужой сервер, своя машина в сети) — это и есть
  явное согласие отправлять туда аудио и текст. До этого момента не передаётся ничего.
- Оператор такого эндпоинта — **отдельный контролёр данных** со своей политикой и своими сроками
  хранения. Автор с ним не связан, не видит, что он хранит, и не может это удалить. Вопросы к той
  копии — к оператору, а не к rcktsci.
- Удалили адрес из настроек — передача прекратилась сразу.

## 5. Логирование

Отладочный журнал **выключен по умолчанию** и включается пользователем в настройках.

Когда он включён, приложение пишет обычный текстовый лог в `%APPDATA%\WinWhisper\winwhisper.log`.
Так как журнал предназначен для разбора диктовки, в нём может оказаться **распознанный текст и
prompt, отправленный на эндпоинт**, вместе с техническими событиями: именами аудиоустройств,
кодами HTTP, таймингами. Файл ограничен 2 МБ и ротируется в один `winwhisper.log.1`.

Журнал никуда не отправляется. Он покидает машину только если пользователь сам приложит его к
описанию проблемы.

## 6. Сроки хранения и удаление

- **Аудио** — живёт только в памяти, пока сегмент обрабатывается. В режиме M4A кодировщику нужен
  файл, поэтому сегмент на несколько миллисекунд появляется как `%TEMP%\WinWhisper-upload.m4a` и
  удаляется на любом исходе, включая ошибки. Огрызок от убитого процесса удалит следующее
  кодирование. Режим WAV диска не касается вообще.
- **Распознанный текст** — не хранится. Вставляется в поле и, если включён отладочный журнал,
  попадает в лог. Истории внутри приложения нет.
- **Настройки и ключ** — лежат до удаления, иначе приложение не переживёт перезапуск.
- **Журналы** — ротируются на 2 МБ, каталог можно удалить в любой момент.
- **Диагностика** — `alive.txt`, `crash.dmp` и отчёты в `%TEMP%` нужны для локального разбора и
  удаляются без последствий.
- **На стороне сервера** — у автора копий нет, поэтому запрашивать у автора нечего. Хранение на
  удалённом эндпоинте определяет его оператор.

**Полное удаление.** Закрыть WinWhisper, удалить `%APPDATA%\WinWhisper`, а если был включён
автозапуск — выполнить `WinWhisper.exe --autostart=off`. Удаление портативного exe само по себе
эти файлы не убирает: пакетом приложение не устанавливалось.

## 7. Учётные данные

API-ключ шифруется Windows DPAPI под текущей учётной записью и хранится в `settings.ini`
base64-блобом. Расшифровать его можно только в том же профиле Windows на той же машине, и в памяти
он живёт лишь пока работает приложение. Наружу ключ уходит только в заголовке `Authorization`
запросов к настроенному эндпоинту. В журнал он не попадает, автору не отправляется и для
локального эндпоинта без аутентификации вообще не нужен.

## 8. Чего приложение не делает

Ни телеметрии, ни аналитики, ни рекламы, ни сторонних SDK, ни учётных записей, ни облачного
хранилища, ни автообновлений, ни отправки отчётов о падениях и статистики использования.

Не диктуйте то, что не готовы отправить на выбранный эндпоинт.

## 9. Изменения

Политика версионируется вместе с исходным кодом: любое изменение видно в истории `PRIVACY.md`.
Дата в начале обновляется при каждом содержательном изменении. Если будущая версия начнёт
обрабатывать данные иначе, это будет описано здесь до её выпуска.

## 10. Контакты

Вопросы и правки: [github.com/rcktsci/WinWhisper/issues](https://github.com/rcktsci/WinWhisper/issues).
