#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <filesystem>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <curl/curl.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using Json = nlohmann::json;
using CharVec = std::vector<char>;
using ByteVec = std::vector<unsigned char>;
using MutexGuard = std::lock_guard<std::mutex>;

struct Config {
    std::string mode = "standalone";       // standalone | server | client
    std::string server_ip = "127.0.0.1";   // Used when mode = client
    int trigger_port = 8090;               // Facial recognition connects here
    int client_port = 8091;                // Server <-> Client bridge port

    std::string gemibot_host = "127.0.0.1";
    int gemibot_port = 8080;
    std::string gemibot_user = "voice_node";
    std::string gemibot_backend = "local"; // local | gemini

    int min_words = 4;
    std::string item_list = "/etc/gemibot/ITEM.list";
    std::string action_list = "/etc/gemibot/action.list";
    std::string lev_bin = "/usr/bin/levenshtein";
    std::string lev_args = "-i -s d -a 3 -H 1 -D";
    std::string short_audio = "/etc/gemibot/sounds/short.wav";

    std::string stt_mode = "google_free";  // google_free | google_cloud | offline
    bool stt_fallback_offline = true;
    std::string google_stt_lang = "en-US";
    std::string google_free_key = "AIzaSyC_9_8-4_chromium_default_key";
    std::string google_cloud_api_key = "";
    std::string offline_stt_cmd = "vosk-cli -m /etc/vosk/model -i {wav}";
    std::string online_stt_cmd = "";
    std::string stt_output_file = "/dev/shm/gtrans.txt";

    std::string tts_mode = "offline";      // offline | online
    std::string offline_tts_cmd = "printf \"%s\" \"{text}\" | piper --model /etc/piper/voice.onnx --output_file {wav}";
    std::string online_tts_cmd = "gtts-cli \"{text}\" --output {wav}";

    int record_sec = 5;
    std::string alsa_device = "default";
    std::string aplay_cmd = "aplay -q {wav}";
    std::string mpg123_cmd = "mpg123 -q {wav}";
    std::string arecord_cmd = "arecord -d {sec} -f S16_LE -r 16000 -c 1 -q {wav}";
};

int active_client_sock = -1;
std::mutex client_mtx;

std::string trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::string replacePlaceholder(std::string tpl, const std::string& key, const std::string& val) {
    size_t pos = 0;
    while ((pos = tpl.find(key, pos)) != std::string::npos) {
        tpl.replace(pos, key.length(), val);
        pos += val.length();
    }
    return tpl;
}

std::string sanitizeForShell(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (char c : input) {
        if (c == '"' || c == '`' || c == '$' || c == '\\' || c == '*' || c == '#' || c == '\n' || c == '\r') {
            out += ' ';
        } else {
            out += c;
        }
    }
    out = trim(out);
    // Strip leading dashes/bullets so CLI tools like gtts-cli never treat text as an option flag
    while (!out.empty() && (out.front() == '-' || out.front() == ' ') ) {
        out.erase(out.begin());
    }
    return trim(out);
}

int countWords(const std::string& str) {
    std::istringstream iss(str);
    std::string word;
    int count = 0;
    while (iss >> word) count++;
    return count;
}

Config loadConfig(const fs::path& filepath) {
    Config cfg;
    std::ifstream file(filepath);
    if (!file) {
        std::cerr << "[Config] Warning: Could not open " << filepath << ", using defaults.\n";
        return cfg;
    }

    std::string line;
    while (std::getline(file, line)) {
        std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed.front() == ';' || trimmed.front() == '#' || trimmed.front() == '[') continue;

        size_t eq = trimmed.find('=');
        if (eq == std::string::npos) continue;

        std::string key = trim(trimmed.substr(0, eq));
        std::string val = trim(trimmed.substr(eq + 1));

        if (val.find('"') == std::string::npos) {
            size_t comment_pos = val.find(" ;");
            if (comment_pos != std::string::npos) val = trim(val.substr(0, comment_pos));
            comment_pos = val.find(" #");
            if (comment_pos != std::string::npos) val = trim(val.substr(0, comment_pos));
        }

        if (key == "mode" || key == "voice_mode") cfg.mode = val;
        else if (key == "server_ip") cfg.server_ip = val;
        else if (key == "trigger_port") cfg.trigger_port = std::stoi(val);
        else if (key == "client_port" || key == "voice_client_port") cfg.client_port = std::stoi(val);
        else if (key == "gemibot_host" || key == "host") cfg.gemibot_host = val;
        else if (key == "gemibot_port" || key == "port") cfg.gemibot_port = std::stoi(val);
        else if (key == "gemibot_user" || key == "user_id") cfg.gemibot_user = val;
        else if (key == "gemibot_backend" || key == "backend") cfg.gemibot_backend = val;
        else if (key == "min_words") cfg.min_words = std::stoi(val);
        else if (key == "item_list") cfg.item_list = val;
        else if (key == "action_list") cfg.action_list = val;
        else if (key == "levenshtein_bin") cfg.lev_bin = val;
        else if (key == "levenshtein_args") cfg.lev_args = val;
        else if (key == "short_phrase_audio" || key == "short_audio") cfg.short_audio = val;
        else if (key == "stt_mode") cfg.stt_mode = val;
        else if (key == "stt_fallback_offline") cfg.stt_fallback_offline = (val == "true" || val == "1");
        else if (key == "google_stt_lang") cfg.google_stt_lang = val;
        else if (key == "google_free_key") cfg.google_free_key = val;
        else if (key == "google_cloud_api_key") cfg.google_cloud_api_key = val;
        else if (key == "offline_stt_cmd") cfg.offline_stt_cmd = val;
        else if (key == "online_stt_cmd") cfg.online_stt_cmd = val;
        else if (key == "stt_output_file") cfg.stt_output_file = val;
        else if (key == "tts_mode") cfg.tts_mode = val;
        else if (key == "offline_tts_cmd") cfg.offline_tts_cmd = val;
        else if (key == "online_tts_cmd") cfg.online_tts_cmd = val;
        else if (key == "record_seconds") cfg.record_sec = std::stoi(val);
        else if (key == "alsa_device") cfg.alsa_device = val;
        else if (key == "aplay_cmd") cfg.aplay_cmd = val;
        else if (key == "mpg123_cmd") cfg.mpg123_cmd = val;
        else if (key == "arecord_cmd") cfg.arecord_cmd = val;
    }
    return cfg;
}

bool isMp3File(const std::string& filepath) {
    if (filepath.find(".mp3") != std::string::npos || filepath.find(".mpg") != std::string::npos) {
        return true;
    }
    std::ifstream f(filepath, std::ios::binary);
    if (!f) return false;
    unsigned char hdr[4] = {0};
    f.read(reinterpret_cast<char*>(hdr), 4);
    if (hdr[0] == 'R' && hdr[1] == 'I' && hdr[2] == 'F' && hdr[3] == 'F') return false;
    if ((hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') || (hdr[0] == 0xFF && (hdr[1] & 0xE0) == 0xE0)) {
        return true;
    }
    return false;
}

void playLocalAudio(const std::string& filepath, const Config& cfg) {
    if (!fs::exists(filepath)) {
        std::cerr << "[Audio] File not found: " << filepath << "\n";
        return;
    }
    std::string tpl = isMp3File(filepath) ? cfg.mpg123_cmd : cfg.aplay_cmd;
    std::string cmd = replacePlaceholder(tpl, "{wav}", "\"" + filepath + "\"");
    int rc = system(cmd.c_str());
    (void)rc;
}

void recordLocalAudio(const std::string& out_wav, const Config& cfg) {
    std::string cmd = replacePlaceholder(cfg.arecord_cmd, "{sec}", std::to_string(cfg.record_sec));
    cmd = replacePlaceholder(cmd, "{wav}", "\"" + out_wav + "\"");
    int rc = system(cmd.c_str());
    (void)rc;
}

bool sendAllBytes(int sock, const void* data, size_t len) {
    const char* ptr = static_cast<const char*>(data);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(sock, ptr + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recvAllBytes(int sock, void* data, size_t len) {
    char* ptr = static_cast<char*>(data);
    size_t recvd = 0;
    while (recvd < len) {
        ssize_t n = recv(sock, ptr + recvd, len - recvd, 0);
        if (n <= 0) return false;
        recvd += static_cast<size_t>(n);
    }
    return true;
}

bool sendFramedFile(int sock, const std::string& msg_type, const std::string& filepath) {
    std::ifstream file(filepath, std::ios::binary | std::ios::ate);
    if (!file) return false;
    uint32_t size = static_cast<uint32_t>(file.tellg());
    file.seekg(0, std::ios::beg);

    CharVec buffer(size);
    if (size > 0 && !file.read(buffer.data(), size)) return false;

    uint32_t net_size = htonl(size);
    if (!sendAllBytes(sock, msg_type.c_str(), 4)) return false;
    if (!sendAllBytes(sock, &net_size, 4)) return false;
    if (size > 0 && !sendAllBytes(sock, buffer.data(), size)) return false;
    return true;
}

bool recvFramedFile(int sock, std::string& msg_type, const std::string& out_path) {
    char type_buf[5] = {0};
    uint32_t net_size = 0;
    if (!recvAllBytes(sock, type_buf, 4)) return false;
    if (!recvAllBytes(sock, &net_size, 4)) return false;

    msg_type = std::string(type_buf);
    uint32_t size = ntohl(net_size);
    CharVec buffer(size);
    if (size > 0 && !recvAllBytes(sock, buffer.data(), size)) return false;

    std::ofstream out(out_path, std::ios::binary);
    if (!out) return false;
    if (size > 0) out.write(buffer.data(), size);
    return true;
}

int connectTcpHost(const std::string& host, int port) {
    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    std::string port_str = std::to_string(port);
    if (getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0) return -1;

    int sock = -1;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock < 0) continue;
        if (connect(sock, p->ai_addr, p->ai_addrlen) == 0) break;
        close(sock);
        sock = -1;
    }
    freeaddrinfo(res);
    return sock;
}

static size_t curlWriteCallback(void* contents, size_t size, size_t nmemb, std::string* userp) {
    userp->append(static_cast<char*>(contents), size * nmemb);
    return size * nmemb;
}

std::string base64EncodeFile(const std::string& filepath) {
std::ifstream file(filepath, std::ios::binary | std::ios::ate);
if (!file) return "";
size_t sz = static_cast<size_t>(file.tellg());
file.seekg(0, std::ios::beg);
ByteVec data(sz);
if (sz > 0) file.read(reinterpret_cast<char*>(data.data()), sz);
static const char* b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string ret;
int i = 0;
unsigned char a3[3];
unsigned char a4[4];
for (unsigned char byte : data) {
a3[i++] = byte;
if (i == 3) {
a4[0] = (a3[0] & 0xfc) >> 2;
a4[1] = ((a3[0] & 0x03) << 4) + ((a3[1] & 0xf0) >> 4);
a4[2] = ((a3[1] & 0x0f) << 2) + ((a3[2] & 0xc0) >> 6);
a4[3] = a3[2] & 0x3f;
for (i = 0; i < 4; i++) ret += b64[a4[i]];
i = 0;
}
}
if (i > 0) {
for (int j = i; j < 3; j++) a3[j] = '\0';
a4[0] = (a3[0] & 0xfc) >> 2;
a4[1] = ((a3[0] & 0x03) << 4) + ((a3[1] & 0xf0) >> 4);
a4[2] = ((a3[1] & 0x0f) << 2) + ((a3[2] & 0xc0) >> 6);
for (int j = 0; j < i + 1; j++) ret += b64[a4[j]];
while (i++ < 3) ret += '=';
}
return ret;
}
std::string runGoogleFreeSTT(const std::string& wav_path, const Config& cfg) {
    std::ifstream file(wav_path, std::ios::binary | std::ios::ate);
    if (!file) return "";
    size_t sz = static_cast<size_t>(file.tellg());
    if (sz == 0) return "";
    file.seekg(0, std::ios::beg);
    CharVec wav_data(sz);
    file.read(wav_data.data(), sz);

    CURL* curl = curl_easy_init();
    if (!curl) return "";

    std::string url = "https://google.com" +
                      cfg.google_stt_lang + "&key=" + cfg.google_free_key;
    std::string response_str;

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: audio/l16; rate=16000;");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, wav_data.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(wav_data.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_str);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

    CURLcode res = curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || response_str.empty()) return "";

    std::istringstream stream(response_str);
    std::string line, best_transcript;
    while (std::getline(stream, line)) {
        auto parsed = Json::parse(line, nullptr, false);
        if (!parsed.is_discarded() && parsed.contains("result") && !parsed.at("result").empty()) {
            auto& alt = parsed.at("result").at(0).at("alternative");
            if (!alt.empty() && alt.at(0).contains("transcript")) {
                best_transcript = alt.at(0).at("transcript").get<std::string>();
            }
        }
    }
    return trim(best_transcript);
}

std::string runGoogleCloudSTT(const std::string& wav_path, const Config& cfg) {
    if (cfg.google_cloud_api_key.empty()) return "";
    std::string b64_audio = base64EncodeFile(wav_path);
    if (b64_audio.empty()) return "";

    Json payload = {
        {"config", {
            {"encoding", "LINEAR16"},
            {"sampleRateHertz", 16000},
            {"languageCode", cfg.google_stt_lang}
        }},
        {"audio", {
            {"content", b64_audio}
        }}
    };
    std::string json_body = payload.dump();

    CURL* curl = curl_easy_init();
    if (!curl) return "";

    std::string url = "https://googleapis.com" + cfg.google_cloud_api_key;
    std::string response_str;

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_str);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

    CURLcode res = curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) return "";

    auto parsed = Json::parse(response_str, nullptr, false);
    if (!parsed.is_discarded() && parsed.contains("results") && !parsed.at("results").empty()) {
        auto& alt = parsed.at("results").at(0).at("alternatives");
        if (!alt.empty() && alt.at(0).contains("transcript")) {
            return trim(alt.at(0).at("transcript").get<std::string>());
        }
    }
    return "";
}

std::string runOfflineSTT(const std::string& wav_path, const Config& cfg) {
std::string cmd = replacePlaceholder(cfg.offline_stt_cmd, "{wav}", """ + wav_path + """);
FILE* pipe = popen(cmd.c_str(), "r");
if (!pipe) return "";
std::string transcript;
char buf[512];
while (fgets(buf, sizeof(buf), pipe) != nullptr) {
transcript += buf;
}
pclose(pipe);
return trim(transcript);
}
std::string runOnlineCliSTT(const std::string& wav_path, const Config& cfg) {
    if (wav_path != "/dev/shm/mic.wav" && fs::exists(wav_path)) {
        fs::copy_file(wav_path, "/dev/shm/mic.wav", fs::copy_options::overwrite_existing);
    }
    if (!cfg.stt_output_file.empty() && fs::exists(cfg.stt_output_file)) {
        fs::remove(cfg.stt_output_file);
    }

    std::string cmd = replacePlaceholder(cfg.online_stt_cmd, "{wav}", "\"" + wav_path + "\"");
    std::cout << "[STT Online Cmd]: " << cmd << "\n";
    FILE* pipe = popen(cmd.c_str(), "r");
    std::string stdout_text;
    if (pipe) {
        char buf[512];
        while (fgets(buf, sizeof(buf), pipe) != nullptr) {
            stdout_text += buf;
        }
        pclose(pipe);
    }

    if (!cfg.stt_output_file.empty() && fs::exists(cfg.stt_output_file)) {
        std::ifstream tf(cfg.stt_output_file);
        std::stringstream ss;
        ss << tf.rdbuf();
        std::string file_text = trim(ss.str());
        std::cout << "[STT File Read (" << cfg.stt_output_file << ")]: \"" << file_text << "\"\n";
        if (!file_text.empty()) return file_text;
    }
    return trim(stdout_text);
}

std::string runSTT(const std::string& wav_path, const Config& cfg) {
    std::string result;
    if (cfg.stt_mode == "online") {
        result = runOnlineCliSTT(wav_path, cfg);
        if (result.empty() && cfg.stt_fallback_offline) {
            std::cerr << "[STT] online CLI returned empty, falling back to offline STT...\n";
            result = runOfflineSTT(wav_path, cfg);
        }
    } else if (cfg.stt_mode == "google_free") {
        result = runGoogleFreeSTT(wav_path, cfg);
        if (result.empty() && cfg.stt_fallback_offline) {
            std::cerr << "[STT] google_free returned empty, falling back to offline STT...\n";
            result = runOfflineSTT(wav_path, cfg);
        }
    } else if (cfg.stt_mode == "google_cloud") {
        result = runGoogleCloudSTT(wav_path, cfg);
        if (result.empty() && cfg.stt_fallback_offline) {
            std::cerr << "[STT] google_cloud returned empty, falling back to offline STT...\n";
            result = runOfflineSTT(wav_path, cfg);
        }
    } else {
        result = runOfflineSTT(wav_path, cfg);
    }
    return result;
}

void generateTTS(const std::string& text, const std::string& out_wav, const Config& cfg) {
    std::string safe_text = sanitizeForShell(text);
    std::string cmd_tpl = (cfg.tts_mode == "online") ? cfg.online_tts_cmd : cfg.offline_tts_cmd;

    // Strip any existing quotes around {text} in config.ini so we never double-quote
    cmd_tpl = replacePlaceholder(cmd_tpl, "\"{text}\"", "{text}");

    std::string cmd = replacePlaceholder(cmd_tpl, "{text}", "\"" + safe_text + "\"");
    cmd = replacePlaceholder(cmd, "{wav}", "\"" + out_wav + "\"");
    std::cout << "[TTS Cmd]: " << cmd << "\n";
    int rc = system(cmd.c_str());
    (void)rc;
}

bool matchAndRunAction(const std::string& transcript, const Config& cfg) {
    if (transcript.empty()) return false;
    std::string clean_text = sanitizeForShell(transcript);

    // Exact format: levenshtein -i -s d -a 3 -H 1 -f ITEM.list "transcript"
    std::string cmd = cfg.lev_bin + " " + cfg.lev_args + " -f \"" + cfg.item_list + "\" \"" + clean_text + "\"";
    std::cout << "[Levenshtein Cmd]: " << cmd << "\n";

    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return false;

    char buffer[512];
    std::string raw_output;
    if (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        raw_output = trim(buffer);
    }
    int status = pclose(pipe);
    int exit_code = WEXITSTATUS(status);

    std::cout << "[Levenshtein Exit]: " << exit_code << " | [Raw Output]: \"" << raw_output << "\"\n";

    if (exit_code == 0 && !raw_output.empty()) {
        // Strip leading distance number + whitespace if -D was not used (e.g., "2 what time is it" -> "what time is it")
        std::string matched_item = raw_output;
        size_t pos = 0;
        while (pos < matched_item.size() && std::isdigit(static_cast<unsigned char>(matched_item[pos]))) {
            pos++;
        }
        if (pos > 0 && pos < matched_item.size() && (matched_item[pos] == ' ' || matched_item[pos] == '\t')) {
            matched_item = trim(matched_item.substr(pos));
        }

        std::ifstream items(cfg.item_list);
        std::ifstream actions(cfg.action_list);
        std::string item_line, action_line;

        while (std::getline(items, item_line) && std::getline(actions, action_line)) {
            if (trim(item_line) == matched_item) {
                std::string act = trim(action_line);
                std::cout << "[Levenshtein Match]: \"" << matched_item << "\" -> Executing: " << act << "\n";
                if (!act.empty()) {
                    int rc = system(act.c_str());
                    (void)rc;
                }
                return true;
            }
        }
        std::cerr << "[Levenshtein Warning]: Matched \"" << matched_item << "\" but no corresponding line found in action.list\n";
    }
    return false;
}

bool isProcessingStatus(const std::string& text) {
    std::string lower = text;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    // Ignore gemibot auto-exec tool steps and raw command/HTML outputs
    if (lower.find("[ai auto-exec") != std::string::npos) return true;
    if (lower.find("auto-exec step") != std::string::npos) return true;
    if (lower.find("/exec ") != std::string::npos) return true;
    if (lower.find("<!doctype html") != std::string::npos) return true;
    if (lower.find("<html") != std::string::npos) return true;

    // Ignore standard status messages
    if (lower.find("thinking") != std::string::npos) return true;
    if (lower.find("processing") != std::string::npos) return true;
    if (lower.find("generating") != std::string::npos) return true;
    if (lower.find("searching") != std::string::npos) return true;
    if (lower.find("please wait") != std::string::npos) return true;
    if (!lower.empty() && lower.front() == '[' && lower.back() == ']') return true;
    return false;
}

std::vector<std::string> splitIntoSentences(const std::string& text) {
    std::vector<std::string> sentences;
    std::string current;
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        current += c;
        bool is_end_punct = (c == '.' || c == '!' || c == '?' || c == '\n');
        bool next_is_space_or_end = (c == '\n') || (i + 1 == text.size()) || std::isspace(static_cast<unsigned char>(text[i + 1]));
        if (is_end_punct && next_is_space_or_end) {
            std::string s = trim(current);
            if (!s.empty()) sentences.push_back(s);
            current.clear();
        }
    }
    std::string rem = trim(current);
    if (!rem.empty()) sentences.push_back(rem);
    return sentences;
}

std::string queryGemibot(const std::string& prompt, const Config& cfg) {
    int sock = connectTcpHost(cfg.gemibot_host, cfg.gemibot_port);
    if (sock < 0) {
        std::cerr << "[Gemibot] Failed to connect to " << cfg.gemibot_host << ":" << cfg.gemibot_port << "\n";
        return "Sorry, I could not connect to Gemibot.";
    }

    // Allow up to 60s total for multi-step auto-exec queries, or 4s idle after final answer arrives
    struct timeval tv{};
    tv.tv_sec = 4;
    tv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    Json reg = {{"command", "register"}, {"user_id", cfg.gemibot_user}};
    std::string reg_str = reg.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
    sendAllBytes(sock, reg_str.c_str(), reg_str.size());

    Json req = {
        {"prompt", prompt},
        {"user_id", cfg.gemibot_user},
        {"private", true},
        {"backend", cfg.gemibot_backend}
    };
    std::string req_str = req.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
    sendAllBytes(sock, req_str.c_str(), req_str.size());

    std::string streamed_chunks;
    std::string final_reply;
    bool in_auto_exec = false;
    int idle_timeouts = 0;
    char ch;
    std::string line;

    while (true) {
        ssize_t n = recv(sock, &ch, 1, 0);
        if (n <= 0) {
            if (n == 0) break; // Server closed connection
            idle_timeouts++;
            // If we already have a clean final reply and not mid-exec, stop waiting
            if (!in_auto_exec && (!final_reply.empty() || !streamed_chunks.empty())) break;
            // Safety cap (~60 seconds max wait)
            if (idle_timeouts >= 15) break;
            continue;
        }
        idle_timeouts = 0;

        if (ch == '\n') {
            std::string clean_line = trim(line);
            line.clear();
            if (clean_line.empty()) continue;

            std::cout << "[Gemibot Raw]: " << clean_line << "\n";
            auto resp = Json::parse(clean_line, nullptr, false);
            if (resp.is_discarded()) continue;

            // Track if gemibot is currently running an auto-exec step
            std::string raw_dump = resp.dump();
            if (raw_dump.find("[AI auto-exec") != std::string::npos || raw_dump.find("/exec ") != std::string::npos) {
                in_auto_exec = true;
                final_reply.clear();
                streamed_chunks.clear();
                continue;
            }

            if (resp.contains("type") && resp.at("type").is_string()) {
                std::string t = resp.at("type").get<std::string>();
                if (t == "status" || t == "thinking" || t == "progress" || t == "system" || t == "exec") continue;
            }

            if (resp.contains("chunk") && resp.at("chunk").is_string()) {
                std::string c_str = resp.at("chunk").get<std::string>();
                if (!isProcessingStatus(c_str)) {
                    in_auto_exec = false;
                    streamed_chunks += c_str;
                }
            } else if (resp.contains("delta") && resp.at("delta").is_string()) {
                std::string d_str = resp.at("delta").get<std::string>();
                if (!isProcessingStatus(d_str)) {
                    in_auto_exec = false;
                    streamed_chunks += d_str;
                }
            }

            for (const char* key : {"response", "answer", "reply", "text", "message"}) {
                if (resp.contains(key) && resp.at(key).is_string()) {
                    std::string candidate = trim(resp.at(key).get<std::string>());
                    if (!candidate.empty() && !isProcessingStatus(candidate)) {
                        in_auto_exec = false;
                        final_reply = candidate;
                    }
                }
            }

            if (resp.value("done", false) || resp.value("final", false) || resp.value("finished", false)) {
                break;
            }
        } else {
            line += ch;
        }
    }

    close(sock);
    if (!final_reply.empty()) return final_reply;
    if (!streamed_chunks.empty()) return trim(streamed_chunks);
    return "I did not get a response from Gemibot.";
}

void deliverAudioFile(const std::string& audio_path, const Config& cfg, int client_sock) {
    if (cfg.mode == "server" && client_sock != -1) {
        sendFramedFile(client_sock, "RESP", audio_path);
    } else {
        playLocalAudio(audio_path, cfg);
    }
}

bool captureNextUtterance(std::string& out_wav, const Config& cfg, int client_sock) {
    if (cfg.mode == "server" && client_sock != -1) {
        // Tell client to record another utterance without playing a greeting first
        if (!sendFramedFile(client_sock, "RECO", cfg.short_audio)) return false;
        std::string msg_type;
        out_wav = "/tmp/client_mic.wav";
        return recvFramedFile(client_sock, msg_type, out_wav) && msg_type == "MICW";
    } else {
        out_wav = "/dev/shm/mic.wav";
        recordLocalAudio(out_wav, cfg);
        return true;
    }
}

void processVoiceSession(const std::string& initial_wav, const Config& cfg, int client_sock = -1) {
    std::string current_wav = initial_wav;
    int consecutive_empty = 0;

    while (true) {
        std::string transcript = runSTT(current_wav, cfg);
        std::cout << "[STT Transcript]: \"" << transcript << "\"\n";

        int words = countWords(transcript);

        // Case 1: Empty STT (nothing heard)
        if (words == 0) {
            consecutive_empty++;
            if (consecutive_empty >= 2) {
                std::cout << "[Session End]: Empty STT twice in a row. Stopping.\n";
                return;
            }
            std::cout << "[Retry]: Empty STT (1/2). Playing short_phrase_audio and listening once more...\n";
            deliverAudioFile(cfg.short_audio, cfg, client_sock);
            if (!captureNextUtterance(current_wav, cfg, client_sock)) return;
            continue;
        }

        // Non-empty STT resets the consecutive empty counter
        consecutive_empty = 0;

        // Case 2: Fuzzy match against ITEM.list -> action.list
        if (matchAndRunAction(transcript, cfg)) {
            return;
        }

        // Case 3: Not empty, not in action list, but under min_words -> play short_phrase_audio & keep trying
        if (words < cfg.min_words) {
            std::cout << "[Word Gate]: " << words << " words (< " << cfg.min_words
                      << "). Playing short_phrase_audio and listening again...\n";
            deliverAudioFile(cfg.short_audio, cfg, client_sock);
            if (!captureNextUtterance(current_wav, cfg, client_sock)) return;
            continue;
        }

        // Case 4: Valid prompt (>= min_words) -> Query Gemibot & speak sentence by sentence
        std::cout << "[Gemibot Query]: Sending prompt...\n";
        std::string reply = queryGemibot(transcript, cfg);
        std::cout << "[Gemibot Final Answer]: " << reply << "\n";

        std::vector<std::string> sentences = splitIntoSentences(reply);
        std::string sentence_wav = "/dev/shm/gemibot_sentence.wav";

        for (size_t i = 0; i < sentences.size(); ++i) {
            std::cout << "[TTS Sentence " << (i + 1) << "/" << sentences.size() << "]: " << sentences[i] << "\n";
            if (fs::exists(sentence_wav)) fs::remove(sentence_wav);
            generateTTS(sentences[i], sentence_wav, cfg);
            deliverAudioFile(sentence_wav, cfg, client_sock);
        }
        return;
    }
}

void triggerListenerLoop(const Config& cfg) {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(cfg.trigger_port);

    if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "[Trigger] Failed to bind port " << cfg.trigger_port << "\n";
        return;
    }
    listen(server_fd, 5);
    std::cout << "[Trigger] Listening for facial recognition audio on port " << cfg.trigger_port << "...\n";

    while (true) {
        int conn = accept(server_fd, nullptr, nullptr);
        if (conn < 0) continue;

        CharVec payload;
        char buf[4096];
        ssize_t n;
        while ((n = recv(conn, buf, sizeof(buf), 0)) > 0) {
            payload.insert(payload.end(), buf, buf + n);
        }
        close(conn);

        if (payload.empty()) continue;

        std::string audio_to_play = "/tmp/face_trigger.audio";
        if (payload.size() < 512) {
            std::string possible_path = trim(std::string(payload.begin(), payload.end()));
            if (fs::exists(possible_path)) {
                audio_to_play = possible_path;
            } else {
                std::ofstream out(audio_to_play, std::ios::binary);
                out.write(payload.data(), payload.size());
            }
        } else {
            std::ofstream out(audio_to_play, std::ios::binary);
            out.write(payload.data(), payload.size());
        }

        if (cfg.mode == "standalone") {
            playLocalAudio(audio_to_play, cfg);
            recordLocalAudio("/dev/shm/mic.wav", cfg);
            processVoiceSession("/dev/shm/mic.wav", cfg);
        } else if (cfg.mode == "server") {
            MutexGuard lock(client_mtx);
            if (active_client_sock != -1) {
                if (sendFramedFile(active_client_sock, "PLAY", audio_to_play)) {
                    std::string msg_type;
                    if (recvFramedFile(active_client_sock, msg_type, "/tmp/client_mic.wav") && msg_type == "MICW") {
                        processVoiceSession("/tmp/client_mic.wav", cfg, active_client_sock);
                    }
                }
            } else {
                std::cerr << "[Server] Trigger received, but no voice client is connected.\n";
            }
        }
    }
}

void runServerMode(const Config& cfg) {
std::thread trigger_thread(triggerListenerLoop, cfg);
trigger_thread.detach();
int server_fd = socket(AF_INET, SOCK_STREAM, 0);
int opt = 1;
setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
sockaddr_in addr{};
addr.sin_family = AF_INET;
addr.sin_addr.s_addr = INADDR_ANY;
addr.sin_port = htons(cfg.client_port);
if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
std::cerr << "[Server] Failed to bind client port " << cfg.client_port << "\n";
return;
}
listen(server_fd, 2);
std::cout << "[Server] Waiting for voice client connection on port " << cfg.client_port << "...\n";
while (true) {
int client_sock = accept(server_fd, nullptr, nullptr);
if (client_sock < 0) continue;
{
MutexGuard lock(client_mtx);
if (active_client_sock != -1) close(active_client_sock);
active_client_sock = client_sock;
}
std::cout << "[Server] Voice client connected.\n";
}
}
void runClientMode(const Config& cfg) {
while (true) {
int sock = connectTcpHost(cfg.server_ip, cfg.client_port);
if (sock < 0) {
std::cerr << "[Client] Cannot reach server " << cfg.server_ip << ":" << cfg.client_port << ", retrying in 3s...\n";
sleep(3);
continue;
}
std::cout << "[Client] Connected to server " << cfg.server_ip << ":" << cfg.client_port << "\n";
while (true) {
std::string msg_type;
if (!recvFramedFile(sock, msg_type, "/tmp/client_incoming.audio")) {
std::cerr << "[Client] Disconnected from server.\n";
break;
}
if (msg_type == "PLAY") {
playLocalAudio("/tmp/client_incoming.audio", cfg);
recordLocalAudio("/tmp/client_mic_out.wav", cfg);
if (!sendFramedFile(sock, "MICW", "/tmp/client_mic_out.wav")) break;
} else if (msg_type == "RESP") {
playLocalAudio("/tmp/client_incoming.audio", cfg);
}
}
close(sock);
sleep(2);
}
}
fs::path getExecutableDir() {
char result[1024];
ssize_t count = readlink("/proc/self/exe", result, sizeof(result) - 1);
if (count > 0) {
result[count] = '\0';
return fs::path(result).parent_path();
}
return fs::current_path();
}
int main(int argc, char* argv[]) {
curl_global_init(CURL_GLOBAL_DEFAULT);
fs::path config_path = getExecutableDir() / "config.ini";
if (!fs::exists(config_path)) {
config_path = fs::exists("/etc/gemibot/config.ini") ? "/etc/gemibot/config.ini" : "config.ini";
}
std::string override_mode;
for (int i = 1; i < argc; ++i) {
std::string arg = argv[i];
if ((arg == "--config" || arg == "-c") && i + 1 < argc) {
config_path = argv[++i];
} else if ((arg == "--mode" || arg == "-m") && i + 1 < argc) {
override_mode = argv[++i];
}
}
Config cfg = loadConfig(config_path);
if (!override_mode.empty()) cfg.mode = override_mode;
std::cout << "=== Gemibot Voice Bridge ===\n"
<< "Config: " << config_path << "\n"
<< "Mode:   " << cfg.mode << "\n"
<< "STT:    " << cfg.stt_mode << " | TTS: " << cfg.tts_mode << "\n";
if (cfg.mode == "client") {
runClientMode(cfg);
} else if (cfg.mode == "server") {
runServerMode(cfg);
} else {
triggerListenerLoop(cfg);
}
curl_global_cleanup();
return 0;
}
