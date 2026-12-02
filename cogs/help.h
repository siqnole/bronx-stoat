#pragma once
#include "stoatpp/bot_module.h"
#include "helpers.h"
#include <map>
#include <set>
#include <mutex>
#include <unordered_map>
#include <algorithm>
#include <iostream>
#include <sstream>
#include <utility>
#include <vector>

namespace bronx::cogs {

class HelpModule : public stoatpp::bot_module {
public:
    struct HelpSession {
        int current_category_idx = 0;
        int current_page_idx = 0;
        std::string user_id;
        std::string prefix;
        std::string server_id;
        std::vector<std::string> categories;
        std::unordered_map<std::string, std::vector<stoatpp::Command>> commands_by_cat;
    };

    struct PromptSession {
        std::string message_id;
        std::string user_id;
    };

private:
    std::unordered_map<std::string, HelpSession> help_sessions_;
    std::unordered_map<std::string, int> pending_bot_unreacts_;
    std::mutex help_mutex_;

    std::unordered_map<std::string, PromptSession> pending_prompts_;
    std::mutex prompt_mutex_;

    static std::string normalize_emoji(std::string emoji) {
        const std::string fe0f = "\xEF\xB8\x8F";
        size_t pos = 0;
        while ((pos = emoji.find(fe0f, pos)) != std::string::npos) {
            emoji.erase(pos, fe0f.size());
        }
        return emoji;
    }

    static std::string clamp_utf8(const std::string& s, size_t max_bytes) {
        if (s.size() <= max_bytes) return s;
        size_t len = max_bytes > 3 ? max_bytes - 3 : max_bytes;
        while (len > 0 && (static_cast<unsigned char>(s[len]) & 0xC0) == 0x80) {
            --len;
        }
        return s.substr(0, len) + "...";
    }

public:
    void register_handlers(stoatpp::cluster& bot) override {
        bot.register_command({
            "help",
            {"h", "commands"},
            "search commands by name or keyword, or browse the command menu.",
            "help [command|keyword|category]",
            {"[command|keyword|category]"},
            [this](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling custom help...\n";

                std::string prefix = bot.config().command_prefix;
                if (bot.config().prefix_resolver) {
                    auto resolved = bot.config().prefix_resolver(bot, msg);
                    bool found_clean = false;
                    for (const auto& r : resolved) {
                        if (r.rfind("<@", 0) != 0) {
                            prefix = r;
                            found_clean = true;
                            break;
                        }
                    }
                    if (!found_clean && !resolved.empty()) {
                        prefix = resolved[0];
                    }
                }

                auto run_help = [this, &bot, msg, args, prefix](std::optional<stoatpp::models::Member> mem_opt) {
                    auto has_cmd_permission = [&](const stoatpp::Command& cmd) -> bool {
                        if (cmd.required_permissions == 0) return true;
                        if (msg.server_id.empty()) return false;
                        if (!mem_opt) return false;
                        auto server = bot.get_server(msg.server_id);
                        if (!server) return false;
                        return bot.has_permission(*server, *mem_opt, cmd.required_permissions);
                    };

                    if (!args.empty()) {
                        std::string target_cmd_name;
                        for (const auto& arg : args) {
                            if (!target_cmd_name.empty()) target_cmd_name += " ";
                            target_cmd_name += arg;
                        }
                        target_cmd_name = to_lower(target_cmd_name);
                        const std::string category_query = to_lower(args[0]);

                        auto all_cmds = bot.get_commands();
                        std::optional<stoatpp::Command> matched_cmd;
                        bool is_owner = bot.is_owner(msg.author.id);
                        for (const auto& cmd : all_cmds) {
                            if (cmd.category == "Owner" && !is_owner) continue;
                            if (!has_cmd_permission(cmd)) continue;
                            std::string cmd_name = cmd.name;
                            std::transform(cmd_name.begin(), cmd_name.end(), cmd_name.begin(), [](unsigned char c) { return std::tolower(c); });
                            if (cmd_name == target_cmd_name) {
                                matched_cmd = cmd;
                                break;
                            }
                            for (const auto& alias : cmd.aliases) {
                                std::string alias_lower = alias;
                                std::transform(alias_lower.begin(), alias_lower.end(), alias_lower.begin(), [](unsigned char c) { return std::tolower(c); });
                                if (alias_lower == target_cmd_name) {
                                    matched_cmd = cmd;
                                    break;
                                }
                            }
                            if (matched_cmd) break;
                        }

                        if (!matched_cmd) {
                            // Fall back: check if the arg is a cog/category name
                            auto all_cmds_cog = bot.get_commands();
                            std::unordered_map<std::string, std::vector<stoatpp::Command>> commands_by_cat_cog;
                            std::vector<std::string> categories_cog;
                            for (const auto& cmd : all_cmds_cog) {
                                if (cmd.category == "Owner" && !is_owner) continue;
                                if (!has_cmd_permission(cmd)) continue;
                                if (!msg.server_id.empty() && g_db) {
                                    std::string cn = cmd.name, mn = cmd.category;
                                    std::transform(cn.begin(), cn.end(), cn.begin(), ::tolower);
                                    std::transform(mn.begin(), mn.end(), mn.begin(), ::tolower);
                                    if (g_db->is_disabled(msg.server_id, cn, mn)) continue;
                                }
                                std::string cat = cmd.category.empty() ? "General" : cmd.category;
                                commands_by_cat_cog[cat].push_back(cmd);
                            }
                            for (const auto& pair : commands_by_cat_cog)
                                categories_cog.push_back(pair.first);
                            std::sort(categories_cog.begin(), categories_cog.end(), [](const std::string& a, const std::string& b) {
                                if (a == "General") return true;
                                if (b == "General") return false;
                                return a < b;
                            });
                            for (auto& pair : commands_by_cat_cog)
                                std::sort(pair.second.begin(), pair.second.end(), [](const auto& a, const auto& b) { return a.name < b.name; });

                            int cog_idx = -1;
                            if (args.size() == 1) {
                                for (size_t i = 0; i < categories_cog.size(); ++i) {
                                    if (to_lower(categories_cog[i]) == category_query) {
                                        cog_idx = static_cast<int>(i);
                                        break;
                                    }
                                }
                            }

                            if (cog_idx >= 0) {
                                HelpSession cog_session;
                                cog_session.current_category_idx = cog_idx;
                                cog_session.current_page_idx = 0;
                                cog_session.user_id = msg.author.id;
                                cog_session.prefix = prefix;
                                cog_session.server_id = msg.server_id;
                                cog_session.categories = categories_cog;
                                cog_session.commands_by_cat = commands_by_cat_cog;

                                auto cog_payload = render_help_page(bot, categories_cog, commands_by_cat_cog, cog_session, prefix);
                                cog_payload.set_interactions({"⏪", "◀", "🟦", "▶", "⏩"});

                                bot.send_message(msg.channel_id, cog_payload, [this, cog_session](stoatpp::models::Message res, bool success) {
                                    if (success && !res.id.empty()) {
                                        std::lock_guard<std::mutex> lock(help_mutex_);
                                        help_sessions_[res.id] = cog_session;
                                    }
                                });
                                return;
                            }

                            std::vector<std::pair<int, stoatpp::Command>> matches;
                            std::istringstream query_stream(target_cmd_name);
                            std::vector<std::string> query_terms;
                            std::string query_term;
                            while (query_stream >> query_term)
                                query_terms.push_back(query_term);

                            for (const auto& [category, commands] : commands_by_cat_cog) {
                                for (const auto& cmd : commands) {
                                    std::string name = to_lower(cmd.name);
                                    std::string description = to_lower(cmd.description);
                                    std::string category_lower = to_lower(category);
                                    std::vector<std::string> aliases;
                                    std::string searchable = name + " " + description +
                                                             " " + category_lower;
                                    for (const auto& alias : cmd.aliases) {
                                        aliases.push_back(to_lower(alias));
                                        searchable += " " + aliases.back();
                                    }

                                    bool contains_all_terms = !query_terms.empty();
                                    for (const auto& term : query_terms) {
                                        if (searchable.find(term) == std::string::npos) {
                                            contains_all_terms = false;
                                            break;
                                        }
                                    }
                                    if (!contains_all_terms) continue;

                                    int score = 6;
                                    if (name.rfind(target_cmd_name, 0) == 0) {
                                        score = 0;
                                    } else if (std::any_of(
                                                   aliases.begin(), aliases.end(),
                                                   [&target_cmd_name](const std::string& alias) {
                                                     return alias.rfind(target_cmd_name, 0) == 0;
                                                   })) {
                                        score = 1;
                                    } else if (name.find(target_cmd_name) != std::string::npos) {
                                        score = 2;
                                    } else if (std::any_of(
                                                   aliases.begin(), aliases.end(),
                                                   [&target_cmd_name](const std::string& alias) {
                                                     return alias.find(target_cmd_name) != std::string::npos;
                                                   })) {
                                        score = 3;
                                    } else if (category_lower.find(target_cmd_name) != std::string::npos) {
                                        score = 4;
                                    } else if (description.find(target_cmd_name) != std::string::npos) {
                                        score = 5;
                                    }
                                    matches.emplace_back(score, cmd);
                                }
                            }

                            std::sort(matches.begin(), matches.end(),
                                      [](const auto& left, const auto& right) {
                                        if (left.first != right.first)
                                            return left.first < right.first;
                                        return left.second.name < right.second.name;
                                      });
                            if (!matches.empty()) {
                                std::string results;
                                const size_t result_count = std::min<size_t>(matches.size(), 6);
                                for (size_t i = 0; i < result_count; ++i) {
                                    const auto& cmd = matches[i].second;
                                    std::string syntax = prefix + cmd.name;
                                    if (!cmd.args.empty()) {
                                        for (const auto& arg : cmd.args)
                                            syntax += " " + arg;
                                    } else if (!cmd.usage.empty()) {
                                        syntax = cmd.usage;
                                    }
                                    results += "**`" + syntax + "`**";
                                    if (!cmd.aliases.empty()) {
                                        results += " *(also ";
                                        for (size_t alias = 0; alias < cmd.aliases.size(); ++alias) {
                                            if (alias) results += ", ";
                                            results += "`" + prefix + cmd.aliases[alias] + "`";
                                        }
                                        results += ")*";
                                    }
                                    if (!cmd.description.empty())
                                        results += "\n" + cmd.description;
                                    results += "\n\n";
                                }
                                if (matches.size() > result_count)
                                    results += "Showing the first " +
                                               std::to_string(result_count) +
                                               " matches. Try a more specific search.\n\n";
                                results += "Tip: use `" + prefix +
                                           "help <command>` for details, or `" +
                                           prefix + "help` to browse categories.";

                                stoatpp::models::MessagePayload search_payload;
                                search_payload.content = " ";
                                stoatpp::models::Embed search_embed;
                                search_embed.set_colour(0x5865F2)
                                    .set_title("Commands matching: " + target_cmd_name)
                                    .set_description(results);
                                search_payload.add_embed(search_embed);
                                bot.send_message(msg.channel_id, search_payload);
                                return;
                            }

                            bot.send_message(
                                msg.channel_id,
                                "No commands found for `" + target_cmd_name +
                                    "`. Try `" + prefix +
                                    "help <keyword>` or `" + prefix + "help` to browse.");
                            return;
                        }

                        if (!msg.server_id.empty() && g_db) {
                            std::string cmd_name = matched_cmd->name;
                            std::string mod_name = matched_cmd->category;
                            std::transform(cmd_name.begin(), cmd_name.end(), cmd_name.begin(), [](unsigned char c) { return std::tolower(c); });
                            std::transform(mod_name.begin(), mod_name.end(), mod_name.begin(), [](unsigned char c) { return std::tolower(c); });
                            if (g_db->is_disabled(msg.server_id, cmd_name, mod_name)) {
                                bot.send_message(msg.channel_id, "" + bronx::emj_warning + " command `" + matched_cmd->name + "` is currently disabled in this server.");
                                return;
                            }
                        }

                        stoatpp::models::MessagePayload payload;
                        payload.content = " ";
                        
                        stoatpp::models::Embed embed;
                        embed.set_colour(0x5865F2)
                             .set_title("Help: " + matched_cmd->name);

                        std::string desc = "";
                        if (!matched_cmd->description.empty()) {
                            desc += "**Description:** " + matched_cmd->description + "\n\n";
                        }

                        std::string syntax = prefix + matched_cmd->name;
                        if (!matched_cmd->args.empty()) {
                            for (const auto& arg : matched_cmd->args) {
                                syntax += " " + arg;
                            }
                        } else if (!matched_cmd->usage.empty()) {
                            syntax = matched_cmd->usage;
                        }
                        desc += "**Syntax:** `" + syntax + "`\n";

                        if (!matched_cmd->aliases.empty()) {
                            desc += "**Aliases:** ";
                            for (size_t a = 0; a < matched_cmd->aliases.size(); ++a) {
                                desc += "`" + prefix + matched_cmd->aliases[a] + "`" + (a + 1 < matched_cmd->aliases.size() ? ", " : "");
                            }
                            desc += "\n";
                        }

                        if (!matched_cmd->category.empty()) {
                            desc += "**Category:** " + matched_cmd->category + "\n";
                        }

                        if (matched_cmd->required_permissions != 0) {
                            desc += "**Permissions Required:** " + format_permission_mask(matched_cmd->required_permissions) + "\n";
                        }

                        if (matched_cmd->cooldown_seconds > 0) {
                            desc += "**Cooldown:** " + std::to_string(matched_cmd->cooldown_seconds) + " seconds\n";
                        }

                        if (!matched_cmd->subcommands.empty()) {
                            desc += "\n**Subcommands / Options:**\n";
                            for (const auto& sub : matched_cmd->subcommands) {
                                desc += "• `" + sub + "`\n";
                            }
                        }

                        embed.set_description(desc);
                        payload.add_embed(embed);
                        bot.send_message(msg.channel_id, payload);
                        return;
                    }

                    auto all_cmds = bot.get_commands();
                    std::unordered_map<std::string, std::vector<stoatpp::Command>> commands_by_cat;
                    std::vector<std::string> categories;
                    
                    bool is_owner = bot.is_owner(msg.author.id);
                    // Group commands by category
                    for (const auto& cmd : all_cmds) {
                        if (cmd.category == "Owner" && !is_owner) continue;
                        if (!has_cmd_permission(cmd)) continue;
                        if (!msg.server_id.empty() && g_db) {
                            std::string cmd_name = cmd.name;
                            std::string mod_name = cmd.category;
                            std::transform(cmd_name.begin(), cmd_name.end(), cmd_name.begin(), ::tolower);
                            std::transform(mod_name.begin(), mod_name.end(), mod_name.begin(), ::tolower);
                            if (g_db->is_disabled(msg.server_id, cmd_name, mod_name)) {
                                continue;
                            }
                        }
                        // Skip the help command itself to avoid listing it repetitively, or put it in General
                        std::string cat = cmd.category.empty() ? "General" : cmd.category;
                        commands_by_cat[cat].push_back(cmd);
                    }

                    // Sort category names, ensure "General" is first if it exists
                    for (const auto& pair : commands_by_cat) {
                        categories.push_back(pair.first);
                    }
                    std::sort(categories.begin(), categories.end(), [](const std::string& a, const std::string& b) {
                        if (a == "General") return true;
                        if (b == "General") return false;
                        return a < b;
                    });

                    if (categories.empty()) {
                        bot.send_message(msg.channel_id, "No commands registered.");
                        return;
                    }

                    // Sort commands within categories
                    for (auto& pair : commands_by_cat) {
                        std::sort(pair.second.begin(), pair.second.end(), [](const auto& a, const auto& b) {
                            return a.name < b.name;
                        });
                    }

                    HelpSession session;
                    session.current_category_idx = 0;
                    session.current_page_idx = 0;
                    session.user_id = msg.author.id;
                    session.prefix = prefix;
                    session.server_id = msg.server_id;
                    session.categories = categories;
                    session.commands_by_cat = commands_by_cat;

                    auto payload = render_help_page(bot, categories, commands_by_cat, session, prefix);
                    payload.set_interactions({"⏪", "◀", "🟦", "▶", "⏩"});

                    bot.send_message(msg.channel_id, payload, [this, session](stoatpp::models::Message res, bool success) {
                        if (success && !res.id.empty()) {
                            std::lock_guard<std::mutex> lock(help_mutex_);
                            help_sessions_[res.id] = session;
                        }
                    });
                };

                if (!msg.server_id.empty()) {
                    bot.fetch_member(msg.server_id, msg.author.id, [run_help](stoatpp::models::Member mem, bool success) {
                        if (success) {
                            run_help(mem);
                        } else {
                            run_help(std::nullopt);
                        }
                    });
                } else {
                    run_help(std::nullopt);
                }
            },
            "General"
        });

        auto handle_help_nav = [this, &bot](const std::string& channel_id,
                                            const std::string& msg_id,
                                            const std::string& user_id,
                                            const std::string& raw_emoji,
                                            bool should_unreact) {
            try {
                if (user_id == bot.current_user().id) return;

                auto unreact_with_tracking = [this, &bot, channel_id, msg_id, raw_emoji, user_id]() {
                    std::string key = msg_id + ":" + user_id + ":" + raw_emoji;
                    {
                        std::lock_guard<std::mutex> l(help_mutex_);
                        pending_bot_unreacts_[key]++;
                    }
                    bot.unreact_from_message(channel_id, msg_id, raw_emoji, user_id,
                        [this, key](bool ok) {
                            if (!ok) {
                                std::lock_guard<std::mutex> l(help_mutex_);
                                auto bit = pending_bot_unreacts_.find(key);
                                if (bit != pending_bot_unreacts_.end()) {
                                    if (--bit->second <= 0) pending_bot_unreacts_.erase(bit);
                                }
                            }
                        });
                };

                std::unique_lock<std::mutex> lock(help_mutex_);
                auto it = help_sessions_.find(msg_id);
                if (it == help_sessions_.end()) return;

                auto session = it->second;
                if (user_id != session.user_id) {
                    lock.unlock();
                    if (should_unreact) unreact_with_tracking();
                    return;
                }

                if (session.categories.empty()) return;
                const auto& categories = session.categories;
                const auto& commands_by_cat = session.commands_by_cat;

                if (session.current_category_idx < 0 ||
                    session.current_category_idx >= static_cast<int>(categories.size())) {
                    session.current_category_idx = 0;
                    session.current_page_idx = 0;
                }

                std::string prefix = session.prefix.empty() ? bot.config().command_prefix : session.prefix;
                std::string emoji = normalize_emoji(raw_emoji);
                bool changed = false;

                // ⏪: Prev Category
                if (emoji == "⏪" || emoji == "⏮") {
                    if (session.current_category_idx > 0) {
                        session.current_category_idx--;
                    } else {
                        session.current_category_idx = static_cast<int>(categories.size()) - 1;
                    }
                    session.current_page_idx = 0;
                    changed = true;
                }
                // ⏩: Next Category
                else if (emoji == "⏩" || emoji == "⏭") {
                    if (session.current_category_idx < static_cast<int>(categories.size()) - 1) {
                        session.current_category_idx++;
                    } else {
                        session.current_category_idx = 0;
                    }
                    session.current_page_idx = 0;
                    changed = true;
                }
                // ◀ / ⬅: Prev Page in Category
                else if (emoji == "◀" || emoji == "⬅") {
                    const std::string& cat = categories[session.current_category_idx];
                    auto cit = commands_by_cat.find(cat);
                    int cmds_size = (cit != commands_by_cat.end()) ? static_cast<int>(cit->second.size()) : 0;
                    int max_pages = (cmds_size + 2) / 3;
                    if (max_pages <= 0) max_pages = 1;

                    if (session.current_page_idx > 0) {
                        session.current_page_idx--;
                    } else {
                        session.current_page_idx = max_pages - 1;
                    }
                    changed = true;
                }
                // ▶ / ➡: Next Page in Category
                else if (emoji == "▶" || emoji == "➡") {
                    const std::string& cat = categories[session.current_category_idx];
                    auto cit = commands_by_cat.find(cat);
                    int cmds_size = (cit != commands_by_cat.end()) ? static_cast<int>(cit->second.size()) : 0;
                    int max_pages = (cmds_size + 2) / 3;
                    if (max_pages <= 0) max_pages = 1;

                    if (session.current_page_idx < max_pages - 1) {
                        session.current_page_idx++;
                    } else {
                        session.current_page_idx = 0;
                    }
                    changed = true;
                }
                // 🟦: Quick Switch Prompt
                else if (emoji == "🟦" || emoji == "U+1F7E6") {
                    {
                        std::lock_guard<std::mutex> prompt_lock(prompt_mutex_);
                        pending_prompts_[channel_id] = {msg_id, user_id};
                    }
                    stoatpp::models::MessagePayload prompt_payload;
                    prompt_payload.content = "<@" + user_id + "> enter a page number or category name to jump to:";
                    prompt_payload.delete_after = 15;
                    bot.send_message(channel_id, prompt_payload);

                    lock.unlock();
                    if (should_unreact) unreact_with_tracking();
                    return;
                }

                if (changed) {
                    it->second.current_category_idx = session.current_category_idx;
                    it->second.current_page_idx = session.current_page_idx;
                    auto payload = render_help_page(bot, categories, commands_by_cat, session, prefix);
                    lock.unlock();

                    bot.edit_message(channel_id, msg_id, payload, [should_unreact, unreact_with_tracking](auto, bool) {
                        if (should_unreact) unreact_with_tracking();
                    });
                } else {
                    lock.unlock();
                    if (should_unreact) unreact_with_tracking();
                }
            } catch (const std::exception& ex) {
                std::cerr << "[bronx help error] Exception in reaction handler: " << ex.what() << "\n";
            }
        };

        bot.on_message_react([handle_help_nav](const stoatpp::events::MessageReact& e) {
            handle_help_nav(e.channel_id, e.id, e.user_id, e.emoji_id, true);
        });

        bot.on_message_unreact([this, &bot, handle_help_nav](const stoatpp::events::MessageUnreact& e) {
            if (e.user_id == bot.current_user().id) return;
            std::string key = e.id + ":" + e.user_id + ":" + e.emoji_id;
            {
                std::lock_guard<std::mutex> l(help_mutex_);
                auto it = pending_bot_unreacts_.find(key);
                if (it != pending_bot_unreacts_.end()) {
                    if (--it->second <= 0) pending_bot_unreacts_.erase(it);
                    return;
                }
            }
            handle_help_nav(e.channel_id, e.id, e.user_id, e.emoji_id, false);
        });

        bot.on_message([this, &bot](const stoatpp::events::Message& e) {
            std::unique_lock<std::mutex> prompt_lock(prompt_mutex_);
            auto it = pending_prompts_.find(e.channel_id);
            if (it != pending_prompts_.end() && it->second.user_id == e.author.id) {
                std::string target_msg_id = it->second.message_id;
                pending_prompts_.erase(it);
                prompt_lock.unlock();

                if (e.content.empty()) return;
                std::string input = e.content;
                std::transform(input.begin(), input.end(), input.begin(), ::tolower);

                std::unique_lock<std::mutex> lock(help_mutex_);
                auto session_it = help_sessions_.find(target_msg_id);
                if (session_it == help_sessions_.end()) return;

                auto session = session_it->second;
                if (session.categories.empty()) return;
                const auto& categories = session.categories;
                const auto& commands_by_cat = session.commands_by_cat;

                if (session.current_category_idx < 0 ||
                    session.current_category_idx >= static_cast<int>(categories.size())) {
                    session.current_category_idx = 0;
                    session.current_page_idx = 0;
                }

                std::string prefix = session.prefix.empty() ? bot.config().command_prefix : session.prefix;

                bool changed = false;
                try {
                    int page_num = std::stoi(input);
                    const std::string& cat = categories[session.current_category_idx];
                    auto cit = commands_by_cat.find(cat);
                    int cmds_size = (cit != commands_by_cat.end()) ? static_cast<int>(cit->second.size()) : 0;
                    int max_pages = (cmds_size + 2) / 3;
                    if (max_pages <= 0) max_pages = 1;
                    
                    if (page_num >= 1 && page_num <= max_pages) {
                        session.current_page_idx = page_num - 1;
                        changed = true;
                    } else {
                        stoatpp::models::MessagePayload err;
                        err.content = "invalid page number.";
                        err.delete_after = 5;
                        bot.send_message(e.channel_id, err);
                    }
                } catch (...) {
                    bool found = false;
                    for (size_t i = 0; i < categories.size(); ++i) {
                        if (to_lower(categories[i]) == input) {
                            session.current_category_idx = static_cast<int>(i);
                            session.current_page_idx = 0;
                            changed = true;
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        stoatpp::models::MessagePayload err;
                        err.content = "invalid category name.";
                        err.delete_after = 5;
                        bot.send_message(e.channel_id, err);
                    }
                }

                if (changed) {
                    session_it->second.current_category_idx = session.current_category_idx;
                    session_it->second.current_page_idx = session.current_page_idx;
                    auto payload = render_help_page(bot, categories, commands_by_cat, session, prefix);
                    lock.unlock();
                    
                    bot.delete_message(e.channel_id, e.id);
                    bot.edit_message(e.channel_id, target_msg_id, payload);
                }
            }
        });
    }

private:
    static std::string to_lower(std::string s) {
        for (auto& c : s) c = std::tolower(static_cast<unsigned char>(c));
        return s;
    }

    static std::string format_permission_mask(int64_t mask) {
        if (mask == 0) return "none";
        std::vector<std::string> perms;
        if (mask & stoatpp::permissions::ManageServer) perms.push_back("manage server");
        if (mask & stoatpp::permissions::ManageChannels) perms.push_back("manage channels");
        if (mask & stoatpp::permissions::ManagePermissions) perms.push_back("manage permissions");
        if (mask & stoatpp::permissions::ManageRole) perms.push_back("manage roles");
        if (mask & stoatpp::permissions::ManageCustomisation) perms.push_back("manage customisation");
        if (mask & stoatpp::permissions::KickMembers) perms.push_back("kick members");
        if (mask & stoatpp::permissions::BanMembers) perms.push_back("ban members");
        if (mask & stoatpp::permissions::TimeoutMembers) perms.push_back("timeout members");
        if (mask & stoatpp::permissions::AssignRoles) perms.push_back("assign roles");
        if (mask & stoatpp::permissions::ChangeNickname) perms.push_back("change nickname");
        if (mask & stoatpp::permissions::ManageNicknames) perms.push_back("manage nicknames");
        if (mask & stoatpp::permissions::ManageAvatar) perms.push_back("manage avatar");
        if (mask & stoatpp::permissions::RemoveAvatars) perms.push_back("remove avatars");
        if (mask & stoatpp::permissions::ViewChannel) perms.push_back("view channel");
        if (mask & stoatpp::permissions::SendMessages) perms.push_back("send messages");
        if (mask & stoatpp::permissions::ManageMessages) perms.push_back("manage messages");
        if (mask & stoatpp::permissions::ManageWebhooks) perms.push_back("manage webhooks");
        if (mask & stoatpp::permissions::CreateInvites) perms.push_back("create invites");
        if (mask & stoatpp::permissions::EmbedLinks) perms.push_back("embed links");
        if (mask & stoatpp::permissions::UploadFiles) perms.push_back("upload files");
        if (mask & stoatpp::permissions::AddReactions) perms.push_back("add reactions");

        std::string result = "";
        for (size_t i = 0; i < perms.size(); ++i) {
            result += perms[i] + (i + 1 < perms.size() ? ", " : "");
        }
        return result;
    }

    stoatpp::models::MessagePayload render_help_page(
        stoatpp::cluster& bot,
        const std::vector<std::string>& categories,
        const std::unordered_map<std::string, std::vector<stoatpp::Command>>& commands_by_cat,
        const HelpSession& session,
        const std::string& prefix
    ) {
        if (categories.empty()) {
            stoatpp::models::MessagePayload empty_payload;
            empty_payload.content = "No commands available.";
            return empty_payload;
        }
        int cat_idx = session.current_category_idx;
        if (cat_idx < 0 || cat_idx >= static_cast<int>(categories.size())) cat_idx = 0;
        const std::string& cat = categories[cat_idx];
        auto cit = commands_by_cat.find(cat);
        static const std::vector<stoatpp::Command> kEmptyCmds;
        const auto& cmds = (cit != commands_by_cat.end()) ? cit->second : kEmptyCmds;

        int commands_per_page = 3;
        int max_pages = (static_cast<int>(cmds.size()) + commands_per_page - 1) / commands_per_page;
        if (max_pages <= 0) max_pages = 1;

        int page = session.current_page_idx;
        if (page < 0 || page >= max_pages) page = 0;

        stoatpp::models::MessagePayload payload;
        payload.content = " ";
        
        stoatpp::models::Embed embed;
        embed.set_colour(0x5865F2)
             .set_title("Help — " + cat + " (" + std::to_string(page + 1) + "/" + std::to_string(max_pages) + ")");

        std::string body = "";

        size_t start_idx = static_cast<size_t>(page) * commands_per_page;
        for (size_t i = start_idx; i < start_idx + commands_per_page && i < cmds.size(); ++i) {
            const auto& cmd = cmds[i];
            body += "• **" + prefix + cmd.name + "**";
            if (!cmd.aliases.empty()) {
                body += " *(aliases: ";
                for (size_t a = 0; a < cmd.aliases.size(); ++a) {
                    body += "`" + prefix + cmd.aliases[a] + "`" + (a + 1 < cmd.aliases.size() ? ", " : "");
                }
                body += ")*";
            }
            body += "\n";

            std::string syntax = prefix + cmd.name;
            if (!cmd.args.empty()) {
                for (const auto& arg : cmd.args) {
                    syntax += " " + arg;
                }
            } else if (!cmd.usage.empty()) {
                syntax = cmd.usage;
            }
            body += "  *syntax:* `" + syntax + "`\n";

            if (!cmd.description.empty()) {
                body += "  *description:* " + cmd.description + "\n";
            }

            if (!cmd.subcommands.empty()) {
                body += "  *subcommands:* ";
                for (size_t s = 0; s < cmd.subcommands.size(); ++s) {
                    if (s > 0) body += ", ";
                    body += "`" + cmd.subcommands[s] + "`";
                }
                body += "\n";
            }
            body += "\n";
        }

        std::string footer = "--- \n**categories:** ";
        for (size_t i = 0; i < categories.size(); ++i) {
            std::string display_name = categories[i];
            if (i == static_cast<size_t>(cat_idx)) {
                footer += "__**[" + display_name + "]**__";
            } else {
                footer += display_name;
            }
            if (i + 1 < categories.size()) footer += " · ";
        }

        constexpr size_t kMaxEmbedDesc = 1950;
        std::string desc;
        if (body.size() + footer.size() <= kMaxEmbedDesc) {
            desc = body + footer;
        } else if (footer.size() + 10 < kMaxEmbedDesc) {
            desc = clamp_utf8(body, kMaxEmbedDesc - footer.size() - 2) + "\n\n" + footer;
        } else {
            desc = clamp_utf8(body + footer, kMaxEmbedDesc);
        }

        embed.set_description(desc);
        payload.add_embed(embed);
        return payload;
    }
};

} // namespace bronx::cogs
