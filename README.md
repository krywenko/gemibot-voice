# gemibot-voice

is secondary program to  facial recognition and gesture  I wrote .  but can work with any  network pushed audio input 

 it works with fuzzy logic

 ```
 git clone https://github.com/rbm78bln/levenshtein.git
make 
cp levenshtein exec to /bin
```

and various TTS or SST engines 
```
pip install SpeechRecognition
sudo apt install python3-gtts
```


```
 once you send  trigger audio. it  it starts recording  then sends it to TTS.  . then processes through levenshtein and compares it to ITEM.list. and process  to the corresponding line in the action.list.
 if it under a certain word count  it will ask you again. until it finds a match. 
 if over a certain word count then it sends it to your  LMM either local or online. so keep your action lines short and if you want a response from llm a longer response.  ie word count of  4 or 5 ..
 example short action ; turn on the lights , what time is it , lock the door . will be process directly and  produce an action directly.
 longer response.  what the current weather in  Toronto Canada. what are the top news stories of the day . what the capital city of France   . this will be sent to LLM  to be processed 

 to create your own welcome.mpg  and sorry.mpg 
 ```
 gtts-cli "What can I do for you?" --output welcome.mpg
 ```

 # Gemibot Voice Bridge (`gemibot-voice`)

A lightweight C++ voice and facial-recognition audio bridge for **Gemibot**. It listens for audio triggers from facial recognition software, plays greetings, records speech, transcribes via online or offline STT, matches local commands with fuzzy Levenshtein distance, and forwards longer prompts to Gemibot for sentence-by-sentence TTS playback.

---

## 1. Operating Modes

`gemibot-voice` runs in one of three modes configured in `config.ini` (or via `--mode`):

| Mode | Description |
| :--- | :--- |
| **`standalone`** | Runs everything on one machine: receives trigger audio, plays it locally, records from the local mic, runs STT/Levenshtein/Gemibot, and speaks the reply locally. |
| **`server`** | Listens for facial recognition triggers on `trigger_port` and streams the greeting audio over `client_port` to a connected `client` node. Receives recorded mic audio back from the client, processes STT/Levenshtein/Gemibot on the server, and streams TTS audio back to the client. |
| **`client`** | Connects to `server_ip:client_port`. Plays incoming audio files (`PLAY` / `RESP`) on local speakers and records local microphone audio when requested (`PLAY` / `RECO`). Ideal for lightweight satellite nodes or routers. |

---

## 2. Command-Line Usage

```bash
./gemibot-voice [OPTIONS]
```

* `-c, --config <path>`: Path to `config.ini` (default search order: `<exe_dir>/config.ini` -> `/etc/gemibot/config.ini` -> `./config.ini`).
* `-m, --mode <mode>`: Override `mode` from `config.ini` (`standalone`, `server`, or `client`).

**Examples:**
```bash
# Run in standalone mode using default config.ini
./gemibot-voice

# Run as server with a custom config path
./gemibot-voice --config /etc/gemibot/config.ini --mode server

# Run as a remote satellite client
./gemibot-voice --mode client
```

---

## 3. Configuration Reference (`config.ini`)

```ini
[network]
mode = standalone              ; standalone | server | client
server_ip = 192.168.1.100      ; Server IP address (used when mode = client)
trigger_port = 8090            ; TCP port where facial recognition sends triggers
client_port = 8091             ; TCP port for Server <-> Client audio framing

[gemibot]
gemibot_host = 127.0.0.1       ; Gemibot server hostname/IP
gemibot_port = 8765            ; Gemibot server TCP port
gemibot_user = voice_bridge    ; User ID registered with Gemibot
gemibot_backend = local        ; local | gemini

[logic]
min_words = 4                  ; Minimum words required to query Gemibot
item_list = /home/stephen/gemibot-bridge/ITEM.list
action_list = /home/stephen/gemibot-bridge/action.list
levenshtein_bin = /usr/bin/levenshtein
levenshtein_args = -i -s d -a 3 -H 1
short_phrase_audio = /home/stephen/gemibot-bridge/sorry.wav

[audio]
stt_mode = online              ; online | google_free | google_cloud | offline
stt_fallback_offline = false   ; Fallback to offline_stt_cmd if online STT returns empty
online_stt_cmd = /path/to/venv/bin/python /home/stephen/gemibot-bridge/gtrans.py
stt_output_file = /dev/shm/gtrans.txt
offline_stt_cmd = vosk-cli -m /etc/vosk/model -i {wav}

; Optional direct REST STT settings (when stt_mode = google_free or google_cloud)
google_stt_lang = en-US
google_free_key = AIzaSyC_9_8-4_chromium_default_key
google_cloud_api_key =

tts_mode = online              ; online | offline
online_tts_cmd = gtts-cli --output {wav} {text}
offline_tts_cmd = printf "%s" "{text}" | piper --model /etc/piper/voice.onnx --output_file {wav}

record_seconds = 5
aplay_cmd = aplay -D plughw:1,0 -q {wav}
mpg123_cmd = mpg123 -a plughw:1,0 -q {wav}
arecord_cmd = arecord -D plughw:2,0 -d {sec} -f S16_LE -r 16000 -c 1 -q /dev/shm/mic.wav
```

---

## 4. Conversation & Decision Pipeline

When `trigger_port` receives an audio file or file path:

1. **Greeting & Capture:** Plays the trigger audio (auto-detecting `.wav` via `aplay` or `.mp3`/`.mpg` via `mpg123`), then records `record_seconds` of audio.
2. **Speech-to-Text (STT):** Transcribes the recording using the configured `stt_mode`.
3. **Empty STT Retry:**
   * If **0 words** are detected on the first try, plays `short_phrase_audio` and listens **one more time**.
   * If **0 words** are detected twice in a row, the session ends.
4. **Fuzzy Command Match (`ITEM.list` -> `action.list`):**
   * Runs `levenshtein` against `ITEM.list`.
   * If a match is found within the configured edit distance (`-a 3`), executes the exact corresponding line number from `action.list` and ends the session.
5. **Minimum Word Gate (`min_words`):**
   * If the phrase is non-empty, did not match `ITEM.list`, and has fewer words than `min_words`, plays `short_phrase_audio` and listens again (repeating until either a valid command/prompt is spoken or an empty STT ends the session).
6. **Gemibot Query & Sentence-by-Sentence TTS:**
   * Prompts with `>= min_words` are sent to Gemibot.
   * Intermediate status and `[AI auto-exec ...]` lines are filtered out.
   * The final answer is split into sentences and spoken sequentially.

---

## 5. Fuzzy Command Files (`ITEM.list` & `action.list`)

Both files must be **line-aligned** (Line `N` in `ITEM.list` triggers Line `N` in `action.list`):

**`ITEM.list`:**
```text
what time is it
turn on the lights
reboot the router
```

**`action.list`:**
```text
date +"It is %I:%M %p" | gtts-cli - | mpg123 -
/usr/local/bin/lights.sh on
ssh root@192.168.1.1 reboot
```

---

## 6. Triggering from Facial Recognition Software or other method 

A script can trigger `gemibot-voice` over TCP port `8090` in two ways:

* **Send a local file path (fastest when on the same machine):**
  ```bash
  echo "/home/stephen/greetings/welcome.mp3" | nc -N 127.0.0.1 8090
  ```
* **Stream raw `.mp3` or `.wav` bytes directly over TCP:**
  ```bash
  cat /home/stephen/greetings/welcome.wav | nc -N 127.0.0.1 8090
  ```

---

## 7. Building & Troubleshooting

### Compile
```bash
g++ -std=c++17 -O2 -Wall gemibot_voice.cpp -o gemibot-voice -pthread -lcurl
```

### Common Fixes
* **ALSA `audio open error: No such file or directory`:** Run `aplay -l` and `arecord -l` to check card/device IDs, and use `plughw:<card>,<device>` in `aplay_cmd`, `mpg123_cmd`, and `arecord_cmd`.
* **Stale STT text:** `gemibot-voice` automatically deletes `stt_output_file` (`/dev/shm/gtrans.txt`) before invoking `online_stt_cmd`. Ensure your STT script writes only clean transcript text to that file.
* **TTS CLI flag errors (`No such option: -`):** Leading markdown bullets (`-`, `*`, `#`) are automatically stripped before passing sentences to TTS.
