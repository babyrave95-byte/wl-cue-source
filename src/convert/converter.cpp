#include "convert/converter.h"
#include "convert/process.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>

namespace fs = std::filesystem;

namespace convert {

using Clock = std::chrono::steady_clock;

static constexpr double MEASURE = 2.0;       // sekunder provkörning per sorts fil
static constexpr double MEASURE_MAX = 20.0;  // så länge får en fil dröja med sin första bild

static double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
static fs::path path_of(const std::string& s) { return fs::u8path(s); }

static double size_of(const std::string& file) {
    std::error_code ec;
    const auto n = fs::file_size(path_of(file), ec);
    return ec ? 0 : double(n);
}

// Filer av samma sort går lika fort, så bara en av dem behöver mätas.
static std::string sort_of(const Item& i, int quality) {
    return i.codec + " " + std::to_string(i.width) + "x" + std::to_string(i.height) + " q" + std::to_string(quality);
}

// Bredvid originalet. En fil som redan finns skrivs aldrig över.
static std::string output_for(const std::string& input) {
    const fs::path in = path_of(input);
    std::error_code ec;
    for (int n = 1;; ++n) {
        fs::path name = in.stem();
        name += n == 1 ? "_wlc1.mov" : "_wlc1 " + std::to_string(n) + ".mov";
        const fs::path out = in.parent_path() / name;
        if (!fs::exists(out, ec) || n > 999) return out.u8string();
    }
}

static void remove_file(const std::string& file) {
    std::error_code ec;
    fs::remove(path_of(file), ec);
}

void Converter::start(const std::string& program) {
    stop();
    program_ = program;
    quit_ = false;
    thread_ = std::thread([this] { run(); });
}

void Converter::stop() {
    { std::lock_guard<std::mutex> lock(m_); quit_ = true; }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

Item* Converter::find(uint64_t id) {
    for (auto& i : items_) if (i.id == id) return &i;
    return nullptr;
}

void Converter::ask(Item item) {
    item.original_bytes = size_of(item.input);
    {
        std::lock_guard<std::mutex> lock(m_);
        // Samma fil i flera cuer konverteras en gång.
        for (auto& i : items_)
            if (i.input == item.input && i.show == item.show && (i.state == State::Asking || i.state == State::Queued || i.state == State::Running)) {
                i.cues.insert(i.cues.end(), item.cues.begin(), item.cues.end());
                return;
            }
        item.id = next_id_++;
        item.state = State::Asking;
        items_.push_back(std::move(item));
        estimate();
    }
    wake_.notify_all();
}

void Converter::set_quality(int q) {
    {
        std::lock_guard<std::mutex> lock(m_);
        quality_ = std::clamp(q, 1, 4);
        estimate();
    }
    wake_.notify_all();
}

int Converter::quality() const { std::lock_guard<std::mutex> lock(m_); return quality_; }

void Converter::accept() {
    {
        std::lock_guard<std::mutex> lock(m_);
        for (auto& i : items_) if (i.state == State::Asking) { i.state = State::Queued; i.quality = quality_; }
    }
    wake_.notify_all();
}

void Converter::decline() {
    std::lock_guard<std::mutex> lock(m_);
    items_.erase(std::remove_if(items_.begin(), items_.end(), [](const Item& i) { return i.state == State::Asking; }), items_.end());
}

void Converter::cancel(uint64_t id) {
    std::lock_guard<std::mutex> lock(m_);
    if (Item* i = find(id)) if (i->state == State::Queued || i->state == State::Running) i->state = State::Canceled;
}

void Converter::cancel_all() {
    std::lock_guard<std::mutex> lock(m_);
    for (auto& i : items_) if (i.state == State::Queued || i.state == State::Running) i.state = State::Canceled;
}

void Converter::clear_finished() {
    std::lock_guard<std::mutex> lock(m_);
    items_.erase(std::remove_if(items_.begin(), items_.end(), [](const Item& i) {
        return (i.state == State::Done && i.collected) || i.state == State::Failed || i.state == State::Canceled;
    }), items_.end());
}

std::vector<Item> Converter::items() const { std::lock_guard<std::mutex> lock(m_); return items_; }

std::vector<Item> Converter::collect() {
    std::lock_guard<std::mutex> lock(m_);
    std::vector<Item> out;
    for (auto& i : items_) if (i.state == State::Done && !i.collected) { i.collected = true; out.push_back(i); }
    return out;
}

bool Converter::busy() const {
    std::lock_guard<std::mutex> lock(m_);
    return std::any_of(items_.begin(), items_.end(), [](const Item& i) { return i.state == State::Queued || i.state == State::Running; });
}

double Converter::free_space(const std::string& file) {
    std::error_code ec;
    const auto s = fs::space(path_of(file).parent_path(), ec);
    return ec ? -1 : double(s.available);
}

void Converter::estimate() {
    // Pågår en konvertering går det inte att provköra samtidigt. Då är den en rimlig måttstock tills vidare.
    const Speed* rough = nullptr;
    for (const auto& i : items_)
        if (i.state == State::Running) {
            const auto s = speeds_.find(sort_of(i, i.quality));
            if (s != speeds_.end()) rough = &s->second;
        }
    for (auto& i : items_) {
        if (i.state != State::Asking && i.state != State::Queued) continue;
        const auto s = speeds_.find(sort_of(i, i.state == State::Queued ? i.quality : quality_));
        const Speed* speed = s != speeds_.end() ? &s->second : rough;
        const bool known = speed && speed->pixels_per_second > 0 && i.pixels() > 0;
        i.unknown = !known && (i.pixels() <= 0 || s != speeds_.end());
        i.seconds = known ? i.pixels() / speed->pixels_per_second : -1;
        i.bytes = known ? i.pixels() * speed->bytes_per_pixel : -1;
    }
}

void Converter::run() {
    std::unique_lock<std::mutex> lock(m_);
    while (!quit_) {
        const int q = quality_;
        uint64_t next = 0;
        int next_quality = q;
        const Item* unmeasured = nullptr;
        for (const auto& i : items_) {
            if (i.state == State::Queued && !next) { next = i.id; next_quality = i.quality; }
            if (i.state == State::Asking && !unmeasured && i.pixels() > 0 && !speeds_.count(sort_of(i, q))) unmeasured = &i;
        }
        if (!next && !unmeasured) { wake_.wait(lock); continue; }
        if (next) { lock.unlock(); convert(next, next_quality); }
        else { const Item copy = *unmeasured; lock.unlock(); measure(copy, q); }
        lock.lock();
        estimate();
    }
}

// Provkör början av filen och ser hur fort det går. Resultatet kastas.
void Converter::measure(Item item, int q) {
    std::error_code ec;
    const fs::path folder = fs::temp_directory_path(ec);
    const std::string out = (folder / ("wlcue-measure-" + std::to_string(Clock::now().time_since_epoch().count()) + ".mov")).u8string();
    const auto started = Clock::now();
    Clock::time_point first_at{}, last_at{};
    double first = 0, last = 0, bytes = 0;
    bool whole = false;
    const int code = run_process({program_, "--convert", std::to_string(q), item.input, out}, [&](const std::string& line) {
        unsigned long long frame = 0;
        if (std::sscanf(line.c_str(), "P %llu", &frame) != 1) return;
        last = double(frame);
        last_at = Clock::now();
        if (first == 0) { first = last; first_at = last_at; }
        bytes = size_of(out + ".partial");
    }, [&] {
        std::lock_guard<std::mutex> lock(m_);
        // Ett ja, ett nej eller en annan kvalitet: mätningen behövs inte längre.
        const Item* i = find(item.id);
        return !quit_ && i && i->state == State::Asking && quality_ == q &&
               !(first > 0 && last > first && since(first_at) > MEASURE) && since(started) < MEASURE_MAX;
    });
    if (code == 0) { whole = true; bytes = size_of(out); }
    remove_file(out + ".partial");
    remove_file(out);
    std::lock_guard<std::mutex> lock(m_);
    const Item* i = find(item.id);
    const double picture = double(item.width) * item.height;
    Speed s;
    if (whole) s = {item.pixels() / std::max(0.05, since(started)), bytes / item.pixels()};
    else if (last > first) s = {(last - first) * picture / std::chrono::duration<double>(last_at - first_at).count(), bytes / (last * picture)};
    else if (quit_ || !i || i->state != State::Asking || quality_ != q) return;   // avbruten, inte omöjlig att mäta
    speeds_[sort_of(item, q)] = s;                                                // 0 = gick inte att mäta, försök inte igen
}

void Converter::convert(uint64_t id, int q) {
    Item item;
    {
        std::lock_guard<std::mutex> lock(m_);
        Item* i = find(id);
        if (!i || i->state != State::Queued) return;
        i->state = State::Running;
        i->output = output_for(i->input);
        item = *i;
    }
    const std::string partial = item.output + ".partial";
    const double picture = double(item.width) * item.height;
    Clock::time_point first_at{};
    double first = 0;
    std::string message;
    const int code = run_process({program_, "--convert", std::to_string(q), item.input, item.output}, [&](const std::string& line) {
        unsigned long long frame = 0, total = 0;
        if (std::sscanf(line.c_str(), "P %llu %llu", &frame, &total) < 1) {
            if (line.rfind("OK ", 0) == 0) message = line.substr(3);
            else if (line.rfind("ERR ", 0) == 0) message = line.substr(4);
            return;
        }
        const double n = double(frame), all = total ? double(total) : item.frames();
        if (first == 0) { first = n; first_at = Clock::now(); }
        const double t = since(first_at), bytes = size_of(partial);
        std::lock_guard<std::mutex> lock(m_);
        Item* i = find(id);
        if (!i || all <= 0) return;
        i->fraction = std::min(0.99, n / all);
        if (t < 1 || n <= first) return;
        const double rate = (n - first) / t;
        i->seconds = std::max(0.0, all - n) / rate;
        i->bytes = bytes / n * all;
        speeds_[sort_of(item, q)] = {rate * picture, bytes / (n * picture)};
        estimate();
    }, [&] {
        std::lock_guard<std::mutex> lock(m_);
        const Item* i = find(id);
        return !quit_ && i && i->state == State::Running;
    });
    if (code != 0) remove_file(partial);
    std::lock_guard<std::mutex> lock(m_);
    Item* i = find(id);
    if (!i) return;
    if (code == 0) {
        i->state = State::Done;
        i->fraction = 1;
        i->seconds = 0;
        i->bytes = size_of(item.output);
        const size_t note = message.find("Note: ");
        i->message = note == std::string::npos ? "" : message.substr(note);
    } else if (i->state == State::Running) {
        i->state = State::Failed;
        i->message = message.empty() ? "The conversion stopped unexpectedly" : message;
    }
}

}
