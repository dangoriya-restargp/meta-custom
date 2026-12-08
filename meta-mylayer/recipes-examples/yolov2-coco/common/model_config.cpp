/* Copyright (c) 2025-2026 Digital Media Professionals Inc. All rights reserved. */
#include "model_config.hpp"
#include <fstream>
#include <iostream>
#include <iomanip>
#include <algorithm>

// ──────────────────────────── ConfigParser ────────────────────────────

int ConfigParser::parse_positional_args(int argc, char* argv[]){
    int consumed = 0;

    // Consume leading non-option arguments from argv[1] onward.
    // Even if no positional entries are registered (e.g. the caller already handled
    // argv[1] manually), we still count non-option tokens so that parse_cli_args
    // knows the correct offset to start option parsing from.
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        // Stop as soon as we hit an option flag
        if (arg[0] == '-') break;

        if (consumed < (int)positionals_.size()) {
            try {
                positionals_[consumed].setter(arg);
            } catch (const std::exception& e) {
                std::cerr << "Error parsing positional argument: " << e.what() << std::endl;
                return -1;
            }
        }
        consumed++;
    }

    return consumed;
}

std::string ConfigParser::trim(const std::string& s) const {
    std::string t = s;
    t.erase(0, t.find_first_not_of(" \t"));
    t.erase(t.find_last_not_of(" \t\r\n") + 1);
    return t;
}

void ConfigParser::add_options(const std::string& flag, const std::string& meta, const std::string& description, 
    std::function<void(const std::string&)> setter, std::function<std::string()> getter, const std::string& alias) {
    fields_.push_back({flag, meta, description, alias, std::move(setter), std::move(getter)});
}

void ConfigParser::add_flag(const std::string& flag, const std::string& description, std::function<void()> setter, const std::string& alias) {
    flags_.push_back({flag, description, alias, std::move(setter)});
}

void ConfigParser::add_positional_arg(const std::string& name, const std::string& description, std::function<void(const std::string&)> setter) {
    positionals_.push_back({name, description, std::move(setter)});
}

bool ConfigParser::parse_cli_args(int argc, char* argv[]) {
    // Parse positional
    int positional_idx = parse_positional_args(argc, argv);
    if (positional_idx == -1) {
        return false; // Error parsing positional arguments
    }

    // Parse named arguments and flags from the remaining argv entries
    for (int i = positional_idx + 1; i < argc; ++i) {
        const std::string arg = argv[i];

        // Check boolean flags first
        auto flag_it = std::find_if(flags_.begin(), flags_.end(), 
                                    [&arg](const FlagEntry& e){ return (e.flag == arg || e.alias == arg); });
        if (flag_it != flags_.end()) {
            flag_it->setter();
            continue;
        }

        // Check named arguments (--key value)
        auto field_it = std::find_if(fields_.begin(), fields_.end(), 
                                     [&arg](const FieldEntry& e){ return (e.flag == arg || e.alias == arg); });
        if (field_it == fields_.end()) {
            std::cerr << "Unrecognized argument or wrong command formatting: " << arg << std::endl;
            return false;
        }
        // Ensure there's a value after the argument flag
        if (i + 1 >= argc) {
            std::cerr << "Expected value after argument: " << arg << std::endl;
            return false;
        }
        // Call the setter with the next argument as value
        try {
            field_it->setter(argv[++i]);
        } catch (const std::exception& e) {
            std::cerr << "Error parsing argument '" << arg << "': " << e.what() << std::endl;
            return false;
        }
    }
    return true;
}

bool ConfigParser::parse_from_yaml(const std::string& path) {
    std::ifstream fin(path);
    if (!fin) {
        std::cerr << "Failed to open config file: " << path << std::endl;
        return false;
    }
    std::string line;
    while (std::getline(fin, line)) {
        auto pos = line.find(':');
        if (pos == std::string::npos) continue;
        std::string key   = trim(line.substr(0, pos));
        std::string value = trim(line.substr(pos + 1));
        if (key.empty() || value.empty()) continue;

        // Find matching field by deriving YAML key: --conf-threshold → conf_threshold
        auto it = std::find_if(fields_.begin(), fields_.end(), [&key](const FieldEntry& e) {
            if (e.flag.size() < 2 || e.flag[0] != '-' || e.flag[1] != '-') return false;
            std::string derived = e.flag.substr(2);
            std::replace(derived.begin(), derived.end(), '-', '_');
            return derived == key;
        });
        if (it == fields_.end()) {
            std::cerr << "Unrecognized config key '" << key << "' in YAML file." << std::endl;
            return false;
        }
        try {
            it->setter(value);
        } catch (const std::exception& e) {
            std::cerr << "Error parsing config field '" << key << "': " << e.what() << std::endl;
            return false;
        }
    }
    return true;
}

// ──────────────────────────── InfoDisplayConfig ────────────────────────────

void InfoDisplayConfig::register_to(ConfigParser& parser) {
        parser.add_flag("--info-all",              "Display all info items",
                  [this]{ show_fps = show_inference = show_memory = show_dram = show_dram_per_frame = show_temperature = show_title = true; });
        parser.add_flag("--info-none",             "Display no info items",
                  [this]{ show_fps = show_inference = show_memory = show_dram = show_dram_per_frame = show_temperature = show_title = false; });
        parser.add_flag("--info-fps",              "Display FPS (default: ON)",               [this]{ show_fps = true; });
        parser.add_flag("--no-info-fps",           "Hide FPS",                                [this]{ show_fps = false; });
        parser.add_flag("--info-inference",        "Display inference time (default: ON)",    [this]{ show_inference = true; });
        parser.add_flag("--no-info-inference",     "Hide inference time",                     [this]{ show_inference = false; });
        parser.add_flag("--info-memory",           "Display memory footprint (default: OFF)", [this]{ show_memory = true; });
        parser.add_flag("--no-info-memory",        "Hide memory footprint",                   [this]{ show_memory = false; });
        parser.add_flag("--info-dram",             "Display DRAM access (default: OFF)",      [this]{ show_dram = true; });
        parser.add_flag("--no-info-dram",          "Hide DRAM access",                        [this]{ show_dram = false; });
        parser.add_flag("--info-dram-per-frame",   "Display DRAM per frame (default: OFF)",   [this]{ show_dram_per_frame = true; });
        parser.add_flag("--no-info-dram-per-frame","Hide DRAM per frame",                     [this]{ show_dram_per_frame = false; });
        parser.add_flag("--info-temperature",      "Display temperature (default: OFF)",      [this]{ show_temperature = true; });
        parser.add_flag("--no-info-temperature",   "Hide temperature",                        [this]{ show_temperature = false; });
        parser.add_flag("--info-title",            "Display title (default: ON)",             [this]{ show_title = true; });
        parser.add_flag("--no-info-title",         "Hide title",                              [this]{ show_title = false; });
}

// ──────────────────────────── AppConfig ────────────────────────────

AppConfig::AppConfig() {
    // Base cli fields
    add_options("--input-mode",       "<mode>",   "Input mode: 'camera', 'image' or 'camera-live' (default: 'camera')",
        [this](const std::string& v){ input_mode = input_mode_from_string(v); },
        [this]{ return std::string(input_mode_to_string(input_mode)); });
    add_options("--image-folder",     "<path>",   "Image folder path (default: 'input/images/')",                       image_folder);
    add_options("--num-frames",       "<n>",      "Number of frames for camera mode (default: -1 infinite)",            num_frames);
    add_options("--num-images",       "<n>",      "Number of images to process in image mode (default: -1 all)",        num_images);
    add_options("--num-buffers",      "<n>",      "Number of buffers for pipelining (default: 4)",                      num_buffers);
    add_options("--osd-width",        "<pixels>", "OSD width in pixels (default: 1280)",                                osd_width);
    add_options("--osd-height",       "<pixels>", "OSD height in pixels (default: 720)",                                osd_height);
    add_options("--width",            "<px>",     "Camera width in pixels (camera mode only)",                          width);
    add_options("--height",           "<px>",     "Camera height in pixels (camera mode only)",                         height);
    add_options("--title",            "<string>", "Set application title",                                              title);
    add_options("--fixed-fps",        "<f>",      "Fixed FPS for camera mode (default: 0 for unlimited)",               fixed_fps);
    add_options("--debug-info",       "<path>",   "Output debug information to the specified directory",                debug_dir);
    add_options("--dump-output",      "<path>",   "Dump output frames to the specified directory (only in image mode). " 
                                                  "Dumped frames size depends on the OSD width and height.",            dump_dir);
    add_options("--dump-format",      "<fmt>",    "Dumped output frames format: 'jpg' or 'raw' (default: 'jpg')",
        [this](const std::string& v){ dump_format = stringToImageDumpFormat(v); },
        [this]{ return imageDumpFormatToString(dump_format); });
    add_options("--dump-quality",     "<q>",      "Dumped output frames OSD blend path: 'high'=CPU/slow, more precise "
                                                  "(default) or 'low'=hardware/fast",
        [this](const std::string& v){ dump_quality = stringToDumpQuality(v); },
        [this]{ return dumpQualityToString(dump_quality); });

    // Info display flags
    info_display_config.register_to(*this);

    // Base cli flags
    add_flag("--help", "Display this help message", [this]{ show_help = true; }, "-h");
}

void AppConfig::display_arguments() const {
    if (get_positionals().empty()) return;
    std::cout << "Arguments:" << std::endl;
    for (const auto& p : get_positionals())
        std::cout << "  " << std::left << std::setw(30) << p.name << p.description << std::endl;
}

void AppConfig::display_options() const {
    std::cout << "Options:" << std::endl;
    for (const auto& f : get_fields()) {
        if (f.description.empty()) continue;
        std::string col = f.flag + " ";
        if (!f.alias.empty()) col += f.alias + " ";
        col += f.meta;
        std::cout << "  " << std::left << std::setw(30) << col << f.description << std::endl;
    }
    std::cout << std::endl << "Flags:" << std::endl;
    for (const auto& f : get_flags()) {
        if (f.description.empty()) continue;
        std::string col = f.flag + " ";
        if (!f.alias.empty()) col += f.alias + " ";
        std::cout << "  " << std::left << std::setw(30) << col << f.description << std::endl;
    }
}

void AppConfig::display_config() const {
    std::cout << "Current Configuration:" << std::endl;
    // Grouped display for input mode and related fields
    std::cout << std::left << std::setw(25) << "input_mode:" << input_mode_to_string(input_mode) << std::endl;
    if (input_mode == InputMode::CAMERA || input_mode == InputMode::CAMERA_LIVE) {
        if (width > 0 && height > 0)
            std::cout << std::left << std::setw(25) << "resolution:" << width << "x" << height << std::endl;
        else
            std::cout << std::left << std::setw(25) << "resolution:" << "camera default resolution" << std::endl;
        if (num_frames != -1)
            std::cout << std::left << std::setw(25) << "num_frames:" << num_frames << std::endl;
    } else if (input_mode == InputMode::IMAGE) {
        if (num_images != -1)
            std::cout << std::left << std::setw(25) << "num_images:" << num_images << std::endl;
    }
    if (!dump_dir.empty()) {
        std::cout << std::left << std::setw(25) << "dump_output:" << dump_dir << std::endl;
        std::cout << std::left << std::setw(25) << "dump_format:" << imageDumpFormatToString(dump_format) << std::endl;
        std::cout << std::left << std::setw(25) << "dump_quality:" << dumpQualityToString(dump_quality) << std::endl;
    }
    // Generic display for all other registered fields
    for (const auto& f : get_fields()) {
        if (!f.getter) continue;
        if (f.flag == "--input-mode" || f.flag == "--width" || f.flag == "--height" ||
            f.flag == "--num-frames" || f.flag == "--num-images" || f.flag == "--dump-output" ||
            f.flag == "--dump-format" || f.flag == "--dump-quality") continue;
        const std::string val = f.getter();
        if (val.empty() || val == "0" || val == "0.00") continue;
        std::string key = f.flag.substr(2);
        std::replace(key.begin(), key.end(), '-', '_');
        std::cout << std::left << std::setw(25) << (key + ":") << val << std::endl;
    }
}

void AppConfig::display_all_help(const char* program_name) const {
    display_usage(program_name);
    std::cout << std::endl;
    display_arguments();
    std::cout << std::endl;
    display_options();
}
