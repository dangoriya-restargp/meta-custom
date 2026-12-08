/* Copyright (c) 2025-2026 Digital Media Professionals Inc. All rights reserved. */
#pragma once
#include <string>
#include <vector>
#include <functional>
#include "parser_utils.hpp"

/**
 * @brief Standalone CLI/YAML argument parser.
 *
 * Supports:
 *   - Named arguments:  --flag <value>  → calls setter(value)
 *   - Boolean flags:    --flag          → calls setter()
 *   - Positional args:  non-option tokens consumed left-to-right
 *
 * Typical usage in a config constructor:
 * @code
 *   add_options("--title", "<string>", "Title for display", title);
 *   add_options("--input-mode", "<mode>", "Input mode: camera or image (default: camera)", [this](const std::string& v){ input_mode = input_mode_from_string(v); });
 *   add_flag("--help",  "Show help", [this]{ show_help = true; });
 *   add_positional_arg("<model>", "Model file (required)", [this](const std::string& v){ model_path = v; });
 * @endcode
 */
class ConfigParser {
protected:
    struct FieldEntry {
        std::string flag, meta, description, alias;
        std::function<void(const std::string&)> setter;
        std::function<std::string()> getter;
    };
    struct FlagEntry {
        std::string flag, description, alias;
        std::function<void()> setter;
    };
    struct PositionalEntry {
        std::string name, description;
        std::function<void(const std::string&)> setter;
    };

    const std::vector<FieldEntry>& get_fields() const { return fields_; }
    const std::vector<FlagEntry>& get_flags() const { return flags_; }
    const std::vector<PositionalEntry>& get_positionals() const { return positionals_; }

private:
    std::vector<FieldEntry> fields_;
    std::vector<FlagEntry> flags_;
    std::vector<PositionalEntry> positionals_;

    /**
     * @brief Parse positional arguments from the command-line.
     * 
     * @param argc Argument count
     * @param argv Argument values
     * @return int Number of positional arguments successfully parsed. Returns -1 if there was an error.
     */
    int parse_positional_args(int argc, char* argv[]);

    /**
     * @brief Trim leading and trailing whitespace from a string.
     * 
     * @param s The input string
     * @return std::string The trimmed string
     */
    std::string trim(const std::string& s) const;

    // Helper functions used by the template methods below.
    // Defined static here so they are visible in every translation unit that
    // instantiates add_options<T> / add_positional_arg<T>.
    static void parse_field(const std::string& s, std::string& v) { v = s; }
    static void parse_field(const std::string& s, int& v)         { v = std::stoi(s); }
    static void parse_field(const std::string& s, float& v)       { v = std::stof(s); }
    static void parse_field(const std::string& s, bool& v)        { v = (s == "true" || s == "1"); }
    static std::string field_to_string(const std::string& v) { return v; }
    static std::string field_to_string(int v)                { return std::to_string(v); }
    static std::string field_to_string(float v)              { char buffer[15]; std::snprintf(buffer, sizeof(buffer), "%.2f", v); return std::string(buffer); }
    static std::string field_to_string(bool v)               { return (v ? "true" : "false"); }

public:
    /**
     * @brief Add a named argument with a value. Example: --title "Demo"
     * 
     * It uses a reference to a config field to set the corresponding value when the argument is parsed.
     * @tparam Topt The type of the config field
     * @param flag The command-line flag (e.g. "--title")
     * @param meta A short description of the expected value (e.g. "<string>")
     * @param description A description of the argument for help messages
     * @param field A reference to the config field to set when the argument is parsed
     * @param alias An optional alias for the argument (e.g. "-t" for "--title") (optional)
     */
    template<typename Topt>
    void add_options(const std::string& flag, const std::string& meta, const std::string& description, Topt& field, const std::string& alias = "") {
        fields_.push_back(FieldEntry{flag, meta, description, alias, 
            [&field](const std::string& v){ ConfigParser::parse_field(v, field); }, 
            [&field]{ return ConfigParser::field_to_string(field); }});
    }

    /**
     * @brief Add a named argument with a value. Example: --title "Demo"
     * 
     * It uses a setter function to set the corresponding config field when the argument is parsed.
     * @param flag The command-line flag (e.g. "--title")
     * @param meta A short description of the expected value (e.g. "<string>")
     * @param description A description of the argument for help messages
     * @param setter A function to call with the argument value when parsed
     * @param getter A function to call when displaying current config values (optional)
     * @param alias An optional alias for the argument (e.g. "-t" for "--title") (optional)
     */ 
    void add_options(const std::string& flag, const std::string& meta, const std::string& description, std::function<void(const std::string&)> setter, std::function<std::string()> getter = nullptr, const std::string& alias = "");

    /** 
     * @brief Add a boolean flag (no value). Example: --help
     * 
     * It uses a setter function to set the corresponding config field when the flag is parsed.
     * @param flag The command-line flag (e.g. "--help")
     * @param description A description of the flag for help messages
     * @param setter A function to call when the flag is parsed
     * @param alias An optional alias for the flag (e.g. "-h" for "--help") (optional)
     */
    void add_flag(const std::string& flag, const std::string& description, std::function<void()> setter, const std::string& alias = "");

    /** 
     * @brief Add a positional argument. Example: <model_path>
     * 
     * Positional arguments are consumed in the order they are added when parsing command-line arguments.
     * @tparam Tpos The type of the config field
     * @param name A name for the positional argument (e.g. "<model_path>")
     * @param description A description of the argument for help messages
     * @param field A reference to the config field to set when the argument is parsed
     */
    template<typename Tpos>
    void add_positional_arg(const std::string& name, const std::string& description, Tpos& field){
        positionals_.push_back(PositionalEntry{name, description, 
            [&field](const std::string& v){ ConfigParser::parse_field(v, field); }});
    }

    /**
    * @brief Add a positional argument. Example: <model_path>
    * 
    * It uses a setter function to set the corresponding config field when the argument is parsed.
    * @param name A name for the positional argument (e.g. "<model_path>")
    * @param description A description of the argument for help messages
    * @param setter A function to call with the argument value when parsed
    */
   void add_positional_arg(const std::string& name, const std::string& description, std::function<void(const std::string&)> setter);

    /** 
     * @brief Parse command-line arguments. 
     * @param argc Argument count
     * @param argv Argument values
     * @return True if parsing was successful, false otherwise
     */
    bool parse_cli_args(int argc, char* argv[]);

    /** 
     * @brief Parse configuration from a simple "key: value" YAML file.
     *  YAML keys are auto-derived from CLI flags: --conf-threshold → conf_threshold
     * @param path Path to the YAML file
     * @return True if loading was successful, false otherwise
     */
    bool parse_from_yaml(const std::string& path);

};

struct InfoDisplayConfig {
    bool show_fps            = true;   /// FPS display (default ON)
    bool show_inference      = true;   /// Inference time display (default ON)
    bool show_memory         = false;  /// Memory usage display (default OFF)
    bool show_dram           = false;  /// DRAM access display (default OFF)
    bool show_dram_per_frame = false;  /// DRAM per-frame display (default OFF)
    bool show_temperature    = false;  /// Temperature display (default OFF)
    bool show_title          = true;   /// Title display (default ON)

    /** Register all InfoDisplay flags into the given parser. */
    void register_to(ConfigParser& parser);
};

struct AppConfig : public ConfigParser {
    // Basic options
    std::string model_path;                 /// Path to the network binary model file
    std::string image_folder;               /// Path to the image folder
    InputMode input_mode = InputMode::CAMERA; /// Input mode (default: camera)
    int num_frames = -1;                    /// Number of frames for camera mode (default: -1 infinite)
    int num_images = -1;                    /// Number of images to process in image mode (default: -1 all)
    int num_buffers = 4;                    /// Number of buffers for pipelining (default: 4)
    int osd_width = 1280;                   /// OSD width (default: 1280)
    int osd_height = 720;                   /// OSD height (default: 720)
    int width = 0;                          /// Camera capture width (0 for default)
    int height = 0;                         /// Camera capture height (0 for default)
    std::string title;                      /// Application title
    float fixed_fps = 0.0f;                 /// Fixed FPS for camera mode (0 for unlimited)
    std::string debug_dir;                  /// Path to the debug directory
    std::string dump_dir;                   /// Path to the dump directory for output frames (only in image mode)
    ImageDumpFormat dump_format = ImageDumpFormat::JPEG; /// Format for dumped output frames: "jpg" (default) or "rgb"
    DumpQuality dump_quality = DumpQuality::HIGH;         /// OSD blend path for dumped frames: "high"=CPU/slow (default), "low"=HW/fast

    // Flags
    bool show_help = false;                 /// Show help message

    // Info display configuration
    InfoDisplayConfig info_display_config; /// Flags for which info items to display on the OSD

    /** AppConfig Constructor */
    AppConfig();

    /** Print positional argument descriptions (only if any are registered). */
    void display_arguments() const;

    /** Print named argument and flag descriptions. */
    void display_options() const;

    /** Display current configuration values. */
    void display_config() const;

    /** Display full help: usage + arguments + options. */
    void display_all_help(const char* program_name) const;

    /** Customize the usage line(s). */
    virtual void display_usage(const char* program_name) const = 0;
};
