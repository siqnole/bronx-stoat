#pragma once
#include "stoatpp/bot_module.h"
#include "helpers.h"
#include "logging.h"
#include <chrono>

namespace bronx::cogs {

inline void send_action_response(stoatpp::cluster& bot, const std::string& server_id, const std::string& channel_id,
                                 const std::string& action_type, const std::unordered_map<std::string, std::string>& placeholders,
                                 const std::string& default_msg, int delete_after = 0) {
    if (server_id.empty() || !g_db) {
        stoatpp::models::MessagePayload payload;
        payload.content = default_msg;
        if (delete_after > 0) payload.delete_after = delete_after;
        bot.send_message(channel_id, payload);
        return;
    }

    auto cfg_opt = g_db->get_action_message(server_id, action_type);
    if (!cfg_opt || (cfg_opt->content.empty() && cfg_opt->embed_json.empty())) {
        stoatpp::models::MessagePayload payload;
        payload.content = default_msg;
        if (delete_after > 0) payload.delete_after = delete_after;
        bot.send_message(channel_id, payload);
        return;
    }

    auto replace_tokens = [&placeholders](std::string text) {
        for (const auto& [token, val] : placeholders) {
            size_t pos = 0;
            while ((pos = text.find(token, pos)) != std::string::npos) {
                text.replace(pos, token.length(), val);
                pos += val.length();
            }
        }
        return text;
    };

    stoatpp::models::MessagePayload payload;
    if (delete_after > 0) payload.delete_after = delete_after;

    if (cfg_opt->message_type == "text" || cfg_opt->embed_json.empty()) {
        std::string text = cfg_opt->content.empty() ? default_msg : cfg_opt->content;
        payload.content = replace_tokens(text);
    } else {
        if (!cfg_opt->content.empty()) {
            payload.content = replace_tokens(cfg_opt->content);
        }
        try {
            nlohmann::json emb = nlohmann::json::parse(cfg_opt->embed_json);
            if (emb.contains("title") && emb["title"].is_string()) {
                emb["title"] = replace_tokens(emb["title"].get<std::string>());
            }
            if (emb.contains("description") && emb["description"].is_string()) {
                emb["description"] = replace_tokens(emb["description"].get<std::string>());
            }
            if (emb.contains("content") && emb["content"].is_string()) {
                std::string c = replace_tokens(emb["content"].get<std::string>());
                if (payload.content.empty()) {
                    payload.content = c;
                }
                emb.erase("content");
            }
            payload.embeds.push_back(emb);
        } catch (...) {
            payload.content = replace_tokens(cfg_opt->content.empty() ? default_msg : cfg_opt->content);
        }
    }
    bot.send_message(channel_id, payload);
}

class ModerationModule : public stoatpp::bot_module {
public:
    void register_handlers(stoatpp::cluster& bot) override {
        bot.register_command({
            "ban",
            {},
            "ban a member from the server.",
            "",
            {"<@user|id>", "[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling ban...\n";

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::BanMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have the required permissions to use this command.");
                        return;
                    }
                }

                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "ban <@user|id> [reason]`");
                    return;
                }

                std::string query = args[0];
                std::string reason = "no reason provided";
                if (args.size() > 1) {
                    reason = "";
                    for (size_t i = 1; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                helpers::resolve_user(bot, msg.server_id, query, [&bot, msg, reason](stoatpp::models::User target_user, stoatpp::models::Member target_member, bool success) {
                    if (!success) {
                        bot.send_message(msg.channel_id, "could not resolve target user for ban.");
                        return;
                    }

                    bot.fetch_member(msg.server_id, msg.author.id, [&bot, msg, target_member, reason, target_user](stoatpp::models::Member exec_member, bool exec_ok) {
                        if (!exec_ok) {
                            bot.send_message(msg.channel_id, "failed to verify executor member settings.");
                            return;
                        }

                        bot.fetch_member(msg.server_id, bot.current_user().id, [&bot, msg, target_member, reason, target_user, exec_member](stoatpp::models::Member bot_member, bool bot_ok) {
                            if (!bot_ok) {
                                bot.send_message(msg.channel_id, "failed to verify bot member settings.");
                                  return;
                            }

                            if (!target_member.id.empty()) {
                                if (!helpers::check_hierarchy(bot, msg.server_id, exec_member, target_member)) {
                                    bot.send_message(msg.channel_id, "hierarchy error: you cannot moderate this user.");
                                    return;
                                }

                                if (!helpers::check_hierarchy(bot, msg.server_id, bot_member, target_member)) {
                                    bot.send_message(msg.channel_id, "hierarchy error: i do not have high enough position to moderate this user.");
                                    return;
                                }
                            }

                            helpers::ban_user_with_links(bot, msg.server_id, target_user.id, reason, msg.author.id, [&bot, msg, target_user, reason](bool action_success) {
                                if (action_success) {
                                    std::unordered_map<std::string, std::string> tokens = {
                                        {"{user}", "<@" + target_user.id + ">"},
                                        {"{username}", target_user.username},
                                        {"{reason}", reason},
                                        {"{moderator}", "<@" + msg.author.id + ">"},
                                        {"{modname}", msg.author.username}
                                    };
                                    send_action_response(bot, msg.server_id, msg.channel_id, "ban", tokens, "successfully banned **" + target_user.username + "**.");
                                    log_moderation_action(bot, msg.server_id, "Ban", msg.author.id, target_user.id, reason, "", msg.channel_id);
                                } else {
                                    bot.send_message(msg.channel_id, "failed to ban user. do i have target permissions?");
                                }
                            });
                        });
                    });
                });
            },
            "Moderation",
            stoatpp::permissions::BanMembers
        });

        bot.register_command({
            "softban",
            {},
            "kick a member and purge their recent messages (ban + instant unban).",
            "",
            {"<@user|id>", "[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling softban...\n";

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::BanMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have permission to ban/softban members.");
                        return;
                    }
                }

                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "softban <@user|id> [reason]`");
                    return;
                }

                std::string query = args[0];
                std::string reason = "no reason provided";
                if (args.size() > 1) {
                    reason = "";
                    for (size_t i = 1; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                helpers::resolve_user(bot, msg.server_id, query, [&bot, msg, reason](stoatpp::models::User target_user, stoatpp::models::Member target_member, bool success) {
                    if (!success) {
                        bot.send_message(msg.channel_id, "could not resolve target user for softban.");
                        return;
                    }

                    bot.fetch_member(msg.server_id, msg.author.id, [&bot, msg, target_member, reason, target_user](stoatpp::models::Member exec_member, bool exec_ok) {
                        if (!exec_ok) {
                            bot.send_message(msg.channel_id, "failed to verify executor member settings.");
                            return;
                        }

                        if (!target_member.id.empty() && !helpers::check_hierarchy(bot, msg.server_id, exec_member, target_member)) {
                            bot.send_message(msg.channel_id, "hierarchy error: you cannot moderate this user.");
                            return;
                        }

                        bot.ban_user(msg.server_id, target_user.id, "[Softban] " + reason, [&bot, msg, target_user, reason](bool ban_ok) {
                            if (ban_ok) {
                                bot.unban_user(msg.server_id, target_user.id, [&bot, msg, target_user, reason](bool) {
                                    std::unordered_map<std::string, std::string> tokens = {
                                        {"{user}", "<@" + target_user.id + ">"},
                                        {"{username}", target_user.username},
                                        {"{reason}", reason},
                                        {"{moderator}", "<@" + msg.author.id + ">"},
                                        {"{modname}", msg.author.username}
                                    };
                                    send_action_response(bot, msg.server_id, msg.channel_id, "softban", tokens, "successfully softbanned **" + target_user.username + "** (messages purged).");
                                    log_moderation_action(bot, msg.server_id, "Softban", msg.author.id, target_user.id, reason, "", msg.channel_id);
                                });
                            } else {
                                bot.send_message(msg.channel_id, "failed to softban user. do i have target permissions?");
                            }
                        });
                    });
                });
            },
            "Moderation",
            stoatpp::permissions::BanMembers
        });

        bot.register_command({
            "unban",
            {},
            "unban a user from the server.",
            "",
            {"<@user|id>", "[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling unban...\n";

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::BanMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have the required permissions to use this command.");
                        return;
                    }
                }

                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "unban <@user|id> [reason]`");
                    return;
                }

                std::string query = args[0];
                std::string reason = "no reason provided";
                if (args.size() > 1) {
                    reason = "";
                    for (size_t i = 1; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                std::thread([&bot, msg, query, reason]() {
                    std::string target_id = query;
                    if (target_id.rfind("<@", 0) == 0 && target_id.back() == '>') {
                        target_id = target_id.substr(2, target_id.size() - 3);
                    }

                    bool target_resolved = false;
                    std::string resolved_id = "";
                    std::string resolved_name = "";

                    auto is_id = [](const std::string& s) {
                        if (s.size() != 26) return false;
                        for (char c : s) {
                            if (!std::isalnum(c)) return false;
                        }
                        return true;
                    };

                    auto to_lower = [](std::string s) {
                        for (auto& c : s) c = std::tolower(c);
                        return s;
                    };

                    auto bans_res = bot.rest().get_server_bans(msg.server_id);
                    if (bans_res.success() && bans_res.body.is_array()) {
                        std::string lower_query = to_lower(target_id);
                        for (const auto& item : bans_res.body) {
                            std::string banned_user_id = "";
                            if (item.contains("id") && item["id"].is_object() && item["id"].contains("user") && item["id"]["user"].is_string()) {
                                banned_user_id = item["id"]["user"].get<std::string>();
                            } else if (item.contains("_id") && item["_id"].is_object() && item["_id"].contains("user") && item["_id"]["user"].is_string()) {
                                banned_user_id = item["_id"]["user"].get<std::string>();
                            }

                            if (banned_user_id.empty()) continue;

                            // 1. Exact ID match
                            if (target_id == banned_user_id) {
                                resolved_id = banned_user_id;
                                if (item.contains("user") && item["user"].is_object() && item["user"].contains("username") && item["user"]["username"].is_string()) {
                                    resolved_name = item["user"]["username"].get<std::string>();
                                } else {
                                    resolved_name = banned_user_id;
                                }
                                target_resolved = true;
                                break;
                            }

                            // 2. Username/display name/tag match
                            if (item.contains("user") && item["user"].is_object()) {
                                auto u_obj = item["user"];
                                std::string username = u_obj.contains("username") && u_obj["username"].is_string() ? u_obj["username"].get<std::string>() : "";
                                std::string display_name = u_obj.contains("display_name") && u_obj["display_name"].is_string() ? u_obj["display_name"].get<std::string>() : "";
                                std::string discriminator = u_obj.contains("discriminator") && u_obj["discriminator"].is_string() ? u_obj["discriminator"].get<std::string>() : "";

                                std::string lower_username = to_lower(username);
                                std::string lower_display = to_lower(display_name);
                                std::string full_tag = username;
                                if (!discriminator.empty()) full_tag += "#" + discriminator;
                                std::string lower_tag = to_lower(full_tag);

                                if (lower_query == lower_username || (!display_name.empty() && lower_query == lower_display) || lower_query == lower_tag) {
                                    resolved_id = banned_user_id;
                                    resolved_name = username.empty() ? banned_user_id : username;
                                    target_resolved = true;
                                    break;
                                }
                            }
                        }
                    }

                    if (!target_resolved) {
                        if (is_id(target_id)) {
                            resolved_id = target_id;
                            resolved_name = target_id;
                            target_resolved = true;
                        }
                    }

                    if (!target_resolved) {
                        bot.send_message(msg.channel_id, "could not resolve target user to unban. please make sure the username or user ID is correct.");
                        return;
                    }

                    helpers::unban_user_with_links(bot, msg.server_id, resolved_id, msg.author.id, [&bot, msg, resolved_id, resolved_name, reason](bool success) {
                        if (success) {
                            std::unordered_map<std::string, std::string> tokens = {
                                {"{user}", "<@" + resolved_id + ">"},
                                {"{reason}", reason},
                                {"{moderator}", "<@" + msg.author.id + ">"},
                                {"{modname}", msg.author.username}
                            };
                            send_action_response(bot, msg.server_id, msg.channel_id, "unban", tokens, "successfully unbanned **" + resolved_name + "**.");
                            log_moderation_action(bot, msg.server_id, "Unban", msg.author.id, resolved_id, reason, "", msg.channel_id);
                        } else {
                            bot.send_message(msg.channel_id, "failed to unban user. make sure the user ID is correct and I have ban permissions.");
                        }
                    });
                }).detach();
            },
            "Moderation",
            stoatpp::permissions::BanMembers
        });

        bot.register_command({
            "linkban",
            {},
            "link or unlink banlists between servers.",
            "",
            {"<server_id/unlink/list/sync>", "[server_id]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::ManageServer)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have the required permissions to use this command.");
                        return;
                    }
                }

                if (args.empty()) {
                    bot.send_message(msg.channel_id,
                        "🔗 **Banlist Linking System**\n"
                        "• `" + msg.prefix + "linkban <other_server_id>` — Send/accept a request to link banlists with another server. Both servers must mutually run this to activate the link.\n"
                        "• `" + msg.prefix + "linkban unlink <other_server_id>` — Terminate a banlist link.\n"
                        "• `" + msg.prefix + "linkban list` — List all active, pending, and incoming links in an embed.\n"
                        "• `" + msg.prefix + "linkban sync` — Sync banlists by banning users currently banned on mutually linked servers.");
                    return;
                }

                std::string action = args[0];
                if (action == "list") {
                    if (!g_db) return;
                    std::thread([&bot, msg]() {
                        auto linked = g_db->get_linked_ban_servers(msg.server_id);
                        auto pending = g_db->get_pending_ban_links(msg.server_id);
                        auto incoming = g_db->get_incoming_ban_links(msg.server_id);

                        std::string desc = "";

                        desc += "### 🔗 Linked Servers\n";
                        if (linked.empty()) {
                            desc += "*None*\n";
                        } else {
                            for (const auto& s_id : linked) {
                                auto s = bot.get_server(s_id);
                                desc += "• " + (s ? s->name : "Unknown Server") + " (`" + s_id + "`)\n";
                            }
                        }

                        desc += "\n### ✉️ Pending Outgoing Requests\n";
                        if (pending.empty()) {
                            desc += "*None*\n";
                        } else {
                            for (const auto& s_id : pending) {
                                auto s = bot.get_server(s_id);
                                desc += "• " + (s ? s->name : "Unknown Server") + " (`" + s_id + "`)\n";
                            }
                        }

                        desc += "\n### 📥 Incoming Requests\n*Run `" + msg.prefix + "linkban <server_id>` to accept.*\n";
                        if (incoming.empty()) {
                            desc += "*None*\n";
                        } else {
                            for (const auto& s_id : incoming) {
                                auto s = bot.get_server(s_id);
                                desc += "• " + (s ? s->name : "Unknown Server") + " (`" + s_id + "`)\n";
                            }
                        }

                        stoatpp::models::MessagePayload payload;
                        nlohmann::json embed = nlohmann::json::object();
                        embed["title"] = "🔗 Banlist Links Status";
                        embed["colour"] = "#2ecc71"; // green
                        embed["description"] = desc;
                        payload.embeds.push_back(embed);

                        bot.send_message(msg.channel_id, payload);
                    }).detach();
                    return;
                }

                if (action == "sync") {
                    if (!g_db) return;
                    std::thread([&bot, msg]() {
                        bot.send_message(msg.channel_id, "🔄 **Syncing banlists...** Fetching bans from mutually linked servers.");

                        auto linked = g_db->get_linked_ban_servers(msg.server_id);
                        if (linked.empty()) {
                            bot.send_message(msg.channel_id, "" + bronx::emj_warning + " This server has no mutually linked servers to sync with. Use `.linkban <server_id>` first.");
                            return;
                        }

                        // Fetch current server's bans
                        std::unordered_set<std::string> current_bans;
                        auto cur_bans_res = bot.rest().get_server_bans(msg.server_id);
                        if (cur_bans_res.success() && cur_bans_res.body.is_array()) {
                            for (const auto& item : cur_bans_res.body) {
                                std::string banned_user_id = "";
                                if (item.contains("id") && item["id"].is_object() && item["id"].contains("user") && item["id"]["user"].is_string()) {
                                    banned_user_id = item["id"]["user"].get<std::string>();
                                } else if (item.contains("_id") && item["_id"].is_object() && item["_id"].contains("user") && item["_id"]["user"].is_string()) {
                                    banned_user_id = item["_id"]["user"].get<std::string>();
                                }
                                if (!banned_user_id.empty()) {
                                    current_bans.insert(banned_user_id);
                                }
                            }
                        }

                        int sync_count = 0;
                        for (const auto& s_id : linked) {
                            auto other_bans_res = bot.rest().get_server_bans(s_id);
                            if (other_bans_res.success() && other_bans_res.body.is_array()) {
                                for (const auto& item : other_bans_res.body) {
                                    std::string banned_user_id = "";
                                    if (item.contains("id") && item["id"].is_object() && item["id"].contains("user") && item["id"]["user"].is_string()) {
                                        banned_user_id = item["id"]["user"].get<std::string>();
                                    } else if (item.contains("_id") && item["_id"].is_object() && item["_id"].contains("user") && item["_id"]["user"].is_string()) {
                                        banned_user_id = item["_id"]["user"].get<std::string>();
                                    }
                                    if (!banned_user_id.empty() && current_bans.find(banned_user_id) == current_bans.end()) {
                                        bot.ban_user(msg.server_id, banned_user_id, "[Linked Ban Sync] Synchronizing banlists", [](bool){});
                                        current_bans.insert(banned_user_id);
                                        sync_count++;
                                    }
                                }
                            }
                        }

                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " **Sync Complete!** Successfully banned **" + std::to_string(sync_count) + "** user(s) from linked servers to sync banlists.");
                    }).detach();
                    return;
                }

                if (action == "unlink") {
                    if (args.size() < 2) {
                        bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "linkban unlink <server_id>`");
                        return;
                    }
                    if (!g_db) return;
                    std::string target_guild_id = args[1];
                    std::thread([&bot, msg, target_guild_id]() {
                        auto other_srv = bot.get_server(target_guild_id);
                        std::string other_name = other_srv ? other_srv->name : target_guild_id;

                        g_db->remove_ban_link(msg.server_id, target_guild_id);
                        bot.send_message(msg.channel_id, "🔓 **Unlinked!** Banlists are no longer synchronized with **" + other_name + "**.");
                    }).detach();
                    return;
                }

                // Default: args[0] is the target server_id
                std::string target_guild_id = action;
                if (target_guild_id.size() != 26) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Invalid server ID. Please provide a valid 26-character server ID.");
                    return;
                }
                if (target_guild_id == msg.server_id) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " You cannot link a server to itself.");
                    return;
                }

                if (!g_db) return;
                std::thread([&bot, msg, target_guild_id, server]() {
                    auto other_srv = bot.get_server(target_guild_id);
                    if (!other_srv) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " I am not currently in that server. Please invite me to that server first!");
                        return;
                    }

                    g_db->add_ban_link(msg.server_id, target_guild_id);

                    auto linked_servers = g_db->get_linked_ban_servers(msg.server_id);
                    bool is_mutual = std::find(linked_servers.begin(), linked_servers.end(), target_guild_id) != linked_servers.end();

                    if (is_mutual) {
                        bot.send_message(msg.channel_id, "🔗 **Banlists are now linked!** Bans from either **" + server->name + "** or **" + other_srv->name + "** will be synchronized to the other.");
                    } else {
                        bot.send_message(msg.channel_id, "✉️ **Link request sent!** An administrator of **" + other_srv->name + "** must run `.linkban " + msg.server_id + "` to complete the link.");
                    }
                }).detach();
            },
            "Moderation",
            stoatpp::permissions::ManageServer
        });


        bot.register_command({
            "kick",
            {},
            "kick a member from the server.",
            "",
            {"<@user|id>", "[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling kick...\n";

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::KickMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have the required permissions to use this command.");
                        return;
                    }
                }

                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "kick <@user|id> [reason]`");
                    return;
                }

                std::string query = args[0];
                std::string reason = "no reason provided";
                if (args.size() > 1) {
                    reason = "";
                    for (size_t i = 1; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                helpers::resolve_user(bot, msg.server_id, query, [&bot, msg, reason](stoatpp::models::User target_user, stoatpp::models::Member target_member, bool success) {
                    if (!success) {
                        bot.send_message(msg.channel_id, "could not resolve target user for kick.");
                        return;
                    }
                    if (target_member.id.empty()) {
                        bot.send_message(msg.channel_id, "error: that user is not in this server.");
                        return;
                    }

                    bot.fetch_member(msg.server_id, msg.author.id, [&bot, msg, target_member, target_user, reason](stoatpp::models::Member exec_member, bool exec_ok) {
                        if (!exec_ok) {
                            bot.send_message(msg.channel_id, "failed to verify executor member settings.");
                            return;
                        }

                        bot.fetch_member(msg.server_id, bot.current_user().id, [&bot, msg, target_member, target_user, exec_member, reason](stoatpp::models::Member bot_member, bool bot_ok) {
                            if (!bot_ok) {
                                bot.send_message(msg.channel_id, "failed to verify bot member settings.");
                                return;
                            }

                            if (!helpers::check_hierarchy(bot, msg.server_id, exec_member, target_member)) {
                                bot.send_message(msg.channel_id, "hierarchy error: you cannot moderate this user.");
                                return;
                            }

                            if (!helpers::check_hierarchy(bot, msg.server_id, bot_member, target_member)) {
                                bot.send_message(msg.channel_id, "hierarchy error: i do not have high enough position to moderate this user.");
                                return;
                            }

                            bot.kick_member(msg.server_id, target_user.id, [&bot, msg, target_user, reason](bool action_success) {
                                if (action_success) {
                                    std::unordered_map<std::string, std::string> tokens = {
                                        {"{user}", "<@" + target_user.id + ">"},
                                        {"{username}", target_user.username},
                                        {"{reason}", reason},
                                        {"{moderator}", "<@" + msg.author.id + ">"},
                                        {"{modname}", msg.author.username}
                                    };
                                    send_action_response(bot, msg.server_id, msg.channel_id, "kick", tokens, "successfully kicked **" + target_user.username + "**.");
                                    log_moderation_action(bot, msg.server_id, "Kick", msg.author.id, target_user.id, reason, "", msg.channel_id);
                                } else {
                                    bot.send_message(msg.channel_id, "failed to kick user.");
                                }
                            });
                        });
                    });
                });
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        bot.register_command({
            "timeout",
            {"mute", "tempmute"},
            "timeout a member (mute/restrict).",
            "timeout <@user|id> <duration> [reason]",
            {"<@user|id>", "<duration>", "[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling timeout...\n";

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::TimeoutMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have the required permissions to use this command.");
                        return;
                    }
                }

                if (args.size() < 2) {
                    bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "timeout <@user|id> <duration> [reason]`");
                    return;
                }

                std::string query = args[0];
                uint64_t seconds = 0;
                size_t consumed = 0;
                if (!helpers::parse_duration_from_args(args, 1, seconds, consumed, true)) {
                    bot.send_message(msg.channel_id, "invalid duration. please specify a duration (e.g. `5m`, `1d`, `24h`, `5h 3s` or raw seconds).");
                    return;
                }

                std::string reason = "no reason provided";
                if (args.size() > 1 + consumed) {
                    reason = "";
                    for (size_t i = 1 + consumed; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                helpers::resolve_user(bot, msg.server_id, query, [&bot, msg, seconds, reason](stoatpp::models::User target_user, stoatpp::models::Member target_member, bool success) {
                    if (!success) {
                        bot.send_message(msg.channel_id, "could not resolve target user.");
                        return;
                    }
                    if (target_member.id.empty()) {
                        bot.send_message(msg.channel_id, "error: that user is not in this server.");
                        return;
                    }

                    bot.fetch_member(msg.server_id, msg.author.id, [&bot, msg, target_member, target_user, seconds, reason](stoatpp::models::Member exec_member, bool exec_ok) {
                        if (!exec_ok) {
                            bot.send_message(msg.channel_id, "failed to verify executor member settings.");
                            return;
                        }

                        bot.fetch_member(msg.server_id, bot.current_user().id, [&bot, msg, target_member, target_user, exec_member, seconds, reason](stoatpp::models::Member bot_member, bool bot_ok) {
                            if (!bot_ok) {
                                bot.send_message(msg.channel_id, "failed to verify bot member settings.");
                                return;
                            }

                            if (!helpers::check_hierarchy(bot, msg.server_id, exec_member, target_member)) {
                                bot.send_message(msg.channel_id, "hierarchy error: you cannot moderate this user.");
                                return;
                            }

                            if (!helpers::check_hierarchy(bot, msg.server_id, bot_member, target_member)) {
                                bot.send_message(msg.channel_id, "hierarchy error: i do not have high enough position to moderate this user.");
                                return;
                            }

                             std::string iso_duration = helpers::get_future_iso_timestamp(static_cast<int>(seconds));
                             bot.timeout_member(msg.server_id, target_user.id, iso_duration, [&bot, msg, target_user, seconds, reason](bool action_success) {
                                 if (action_success) {
                                     auto now_unix = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                                     auto expires_unix = now_unix + seconds;
                                     log_moderation_action(bot, msg.server_id, "Timeout", msg.author.id, target_user.id, reason, "Duration: " + helpers::format_duration(seconds), msg.channel_id);

                                     int count = 1;
                                     if (g_db) {
                                         count = g_db->get_timeout_count(msg.server_id, target_user.id);
                                     }

                                     std::string count_str;
                                     if (count == 1) {
                                         count_str = "this is their first timeout";
                                     } else {
                                         count_str = "timeout " + std::to_string(count);
                                     }

                                     std::unordered_map<std::string, std::string> tokens = {
                                         {"{user}", "<@" + target_user.id + ">"},
                                         {"{username}", target_user.username},
                                         {"{reason}", reason},
                                         {"{duration}", helpers::format_duration(seconds)},
                                         {"{expires}", stoatpp::utils::format_timestamp(expires_unix, "R")},
                                         {"{moderator}", "<@" + msg.author.id + ">"},
                                         {"{modname}", msg.author.username},
                                         {"{timeouts}", count_str}
                                     };
                                     send_action_response(bot, msg.server_id, msg.channel_id, "timeout", tokens, "successfully timed out **" + target_user.username + "** until " + stoatpp::utils::format_timestamp(expires_unix, "R") + " (" + count_str + ").");
                                 } else {
                                     bot.send_message(msg.channel_id, "failed to set timeout.");
                                 }
                             });
                        });
                    });
                });
            },
            "Moderation",
            stoatpp::permissions::TimeoutMembers
        });

        bot.register_command({
            "untimeout",
            {"unmute"},
            "removes timeout/mute from a member.",
            "unmute <@user|id> [reason]",
            {"<@user|id>", "[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (args.empty()) {
                    bot.send_message(msg.channel_id, "Usage: `" + (msg.prefix.empty() ? "." : msg.prefix) + "unmute <@user|id> [reason]`");
                    return;
                }

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::TimeoutMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have permission to unmute members.");
                        return;
                    }
                }

                std::string query = args[0];
                std::string reason = "no reason provided";
                if (args.size() > 1) {
                    reason = "";
                    for (size_t i = 1; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                helpers::resolve_user(bot, msg.server_id, query, [&bot, msg, reason](stoatpp::models::User target_user, stoatpp::models::Member target_member, bool success) {
                    if (!success) {
                        bot.send_message(msg.channel_id, "could not resolve target user.");
                        return;
                    }

                    bot.fetch_member(msg.server_id, msg.author.id, [&bot, msg, target_member, target_user, reason](stoatpp::models::Member exec_member, bool exec_ok) {
                        if (!exec_ok) {
                            bot.send_message(msg.channel_id, "failed to verify executor member settings.");
                            return;
                        }

                        bot.fetch_member(msg.server_id, bot.current_user().id, [&bot, msg, target_member, target_user, exec_member, reason](stoatpp::models::Member bot_member, bool bot_ok) {
                            if (!bot_ok) {
                                bot.send_message(msg.channel_id, "failed to verify bot member settings.");
                                return;
                            }

                            if (!helpers::check_hierarchy(bot, msg.server_id, exec_member, target_member)) {
                                bot.send_message(msg.channel_id, "hierarchy error: you cannot moderate this user.");
                                return;
                            }

                            if (!helpers::check_hierarchy(bot, msg.server_id, bot_member, target_member)) {
                                bot.send_message(msg.channel_id, "hierarchy error: i do not have high enough position to moderate this user.");
                                return;
                            }

                            bot.remove_timeout(msg.server_id, target_user.id, [&bot, msg, target_user, reason](bool action_success) {
                                if (action_success) {
                                    log_moderation_action(bot, msg.server_id, "Untimeout", msg.author.id, target_user.id, reason, "Removed timeout", msg.channel_id);
                                    bot.send_message(msg.channel_id, "🔊 Successfully unmuted **" + target_user.username + "**.");
                                } else {
                                    bot.send_message(msg.channel_id, "failed to remove timeout or user is not timed out.");
                                }
                            });
                        });
                    });
                });
            },
            "Moderation",
            0,
            stoatpp::permissions::TimeoutMembers
        });

        bot.register_command({
            "warn",
            {},
            "warn a member from the server.",
            "",
            {"<@user|id>", "[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling warn...\n";

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::KickMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have the required permissions to use this command.");
                        return;
                    }
                }

                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "warn <@user|id> [reason]`");
                    return;
                }

                std::string query = args[0];
                std::string reason = "no reason provided";
                if (args.size() > 1) {
                    reason = "";
                    for (size_t i = 1; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                helpers::resolve_user(bot, msg.server_id, query, [&bot, msg, reason](stoatpp::models::User target_user, stoatpp::models::Member target_member, bool success) {
                    if (!success) {
                        bot.send_message(msg.channel_id, "could not resolve target user for warn.");
                        return;
                    }
                    if (target_member.id.empty()) {
                        bot.send_message(msg.channel_id, "error: that user is not in this server.");
                        return;
                    }

                    bot.fetch_member(msg.server_id, msg.author.id, [&bot, msg, target_member, reason, target_user](stoatpp::models::Member exec_member, bool exec_ok) {
                        if (!exec_ok) {
                            bot.send_message(msg.channel_id, "failed to verify executor member settings.");
                            return;
                        }

                        if (!helpers::check_hierarchy(bot, msg.server_id, exec_member, target_member)) {
                            bot.send_message(msg.channel_id, "hierarchy error: you cannot moderate this user.");
                            return;
                        }

                        log_moderation_action(bot, msg.server_id, "Warn", msg.author.id, target_user.id, reason, "", msg.channel_id);

                        int count = 1;
                        if (g_db) {
                            count = g_db->get_warn_count(msg.server_id, target_user.id);
                        }

                        std::string count_str;
                        if (count == 1) {
                            count_str = "this is their first warning";
                        } else {
                            count_str = "warning " + std::to_string(count);
                        }

                        std::unordered_map<std::string, std::string> tokens = {
                            {"{user}", "<@" + target_user.id + ">"},
                            {"{username}", target_user.username},
                            {"{reason}", reason},
                            {"{moderator}", "<@" + msg.author.id + ">"},
                            {"{modname}", msg.author.username},
                            {"{warns}", count_str}
                        };
                        send_action_response(bot, msg.server_id, msg.channel_id, "warn", tokens, "successfully warned **" + target_user.username + "** (" + count_str + ").");

                        // ── Auto-Punishment Escalation Ladder ─────────────
                        if (count == 3) {
                            std::string iso_duration = helpers::get_future_iso_timestamp(3600);
                            bot.timeout_member(msg.server_id, target_user.id, iso_duration, [&bot, msg, target_user](bool to_ok) {
                                if (to_ok) {
                                    log_moderation_action(bot, msg.server_id, "Timeout", bot.current_user().id, target_user.id, "Auto-escalation: reached 3 warnings", "1 hour", msg.channel_id);
                                    bot.send_message(msg.channel_id, "🔇 **Auto-Escalation**: <@" + target_user.id + "> reached 3 warnings and was placed on timeout for 1 hour.");
                                }
                            });
                        } else if (count == 5) {
                            if (g_db) {
                                auto jcfg_opt = g_db->get_jail_config(msg.server_id);
                                if (jcfg_opt && !jcfg_opt->jail_role_id.empty()) {
                                    std::string orig_roles = "";
                                    for (size_t i = 0; i < target_member.roles.size(); ++i) {
                                        orig_roles += target_member.roles[i] + (i + 1 < target_member.roles.size() ? "," : "");
                                    }
                                    nlohmann::json edit_fields;
                                    edit_fields["roles"] = { jcfg_opt->jail_role_id };
                                    bot.rest().edit_member(msg.server_id, target_user.id, edit_fields);

                                    auto now_u = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                                    Database::ActiveJail jail;
                                    jail.server_id = msg.server_id;
                                    jail.user_id = target_user.id;
                                    jail.roles = orig_roles;
                                    jail.jailed_at = now_u;
                                    jail.expires_at = 0;
                                    g_db->add_active_jail(jail);

                                    log_moderation_action(bot, msg.server_id, "Jail", bot.current_user().id, target_user.id, "Auto-escalation: reached 5 warnings", "indefinitely", msg.channel_id);
                                    bot.send_message(msg.channel_id, "⛓️ **Auto-Escalation**: <@" + target_user.id + "> reached 5 warnings and was sent to jail.");
                                } else {
                                    std::string iso_duration = helpers::get_future_iso_timestamp(86400);
                                    bot.timeout_member(msg.server_id, target_user.id, iso_duration, [&bot, msg, target_user](bool) {
                                        log_moderation_action(bot, msg.server_id, "Timeout", bot.current_user().id, target_user.id, "Auto-escalation: reached 5 warnings (24h timeout)", "24 hours", msg.channel_id);
                                        bot.send_message(msg.channel_id, "🔇 **Auto-Escalation**: <@" + target_user.id + "> reached 5 warnings and was placed on timeout for 24 hours.");
                                    });
                                }
                            }
                        } else if (count >= 7) {
                            bot.ban_user(msg.server_id, target_user.id, "Auto-escalation: reached " + std::to_string(count) + " warnings", [&bot, msg, target_user, count](bool ban_ok) {
                                if (ban_ok) {
                                    log_moderation_action(bot, msg.server_id, "Ban", bot.current_user().id, target_user.id, "Auto-escalation: reached " + std::to_string(count) + " warnings", "", msg.channel_id);
                                    bot.send_message(msg.channel_id, "🔨 **Auto-Escalation**: <@" + target_user.id + "> reached " + std::to_string(count) + " warnings and has been banned.");
                                }
                            });
                        }
                    });
                });
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        bot.register_command({
            "jail",
            {},
            "jail a member or manage jail configuration.",
            "",
            {"<@user|id/setup/role/channel>", "[args...]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling jail...\n";

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::KickMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have the required permissions to use this command.");
                        return;
                    }
                }

                if (args.empty()) {
                    bot.send_message(msg.channel_id, 
                        "⚖️ **Jail System Commands:**\n"
                        "• `" + msg.prefix + "jail setup` — Automatically configure jail role and jail channel overrides.\n"
                        "• `" + msg.prefix + "jail role <@role|role_id>` — Manually set jail role.\n"
                        "• `" + msg.prefix + "jail channel <#channel|channel_id>` — Manually set jail channel.\n"
                        "• `" + msg.prefix + "jail <@user|id> [duration] [reason]` — Jail a member.");
                    return;
                }

                std::string cmd_arg = args[0];
                if (cmd_arg == "setup") {
                    std::thread([&bot, msg]() {
                        bot.send_message(msg.channel_id, "⚙️ Setting up jail role and channel...");
                        
                        // 1. Create role
                        auto role_res = bot.rest().create_role(msg.server_id, "Jailed");
                        if (!role_res.success()) {
                            bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to create Jailed role: " + std::to_string(role_res.status_code) + " — " + role_res.error_message());
                            return;
                        }
                        
                        std::string jail_role_id = "";
                        if (role_res.body.contains("id") && role_res.body["id"].is_string()) {
                            jail_role_id = role_res.body["id"].get<std::string>();
                        } else if (role_res.body.contains("role") && role_res.body["role"].is_object() && role_res.body["role"].contains("id") && role_res.body["role"]["id"].is_string()) {
                            jail_role_id = role_res.body["role"]["id"].get<std::string>();
                        }

                        if (jail_role_id.empty()) {
                            bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to parse Jailed role ID.");
                            return;
                        }

                        // 2. Create channel
                        auto chan_res = bot.rest().create_channel(msg.server_id, "Text", "jail");
                        if (!chan_res.success()) {
                            bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to create jail channel: " + std::to_string(chan_res.status_code) + " — " + chan_res.error_message());
                            return;
                        }

                        std::string jail_channel_id = chan_res.body["_id"].get<std::string>();

                        // 3. Set overrides
                        auto srv_chans_res = bot.rest().get_server_channels(msg.server_id);
                        if (srv_chans_res.success() && srv_chans_res.body.is_array()) {
                            for (const auto& ch_json : srv_chans_res.body) {
                                auto c = stoatpp::models::Channel::from_json(ch_json);
                                if (c.channel_type == "TextChannel" || c.channel_type == "VoiceChannel") {
                                    if (c.id == jail_channel_id) {
                                        bot.rest().set_channel_permission(c.id, jail_role_id, 
                                            stoatpp::permissions::ViewChannel | stoatpp::permissions::SendMessages | stoatpp::permissions::ReadMessageHistory, 0);
                                    } else {
                                        bot.rest().set_channel_permission(c.id, jail_role_id, 0, stoatpp::permissions::ViewChannel);
                                    }
                                }
                            }
                        }

                        // 4. Save config
                        Database::JailConfig cfg;
                        cfg.server_id = msg.server_id;
                        cfg.jail_role_id = jail_role_id;
                        cfg.jail_channel_id = jail_channel_id;
                        g_db->save_jail_config(cfg);

                        // Clear server cache so new role is fetched
                        auto fresh_res = bot.rest().get_server(msg.server_id);
                        if (fresh_res.success()) {
                            bot.cache_server(stoatpp::models::Server::from_json(fresh_res.body));
                        }

                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Setup complete! Created Jailed role and <#" + jail_channel_id + "> channel with proper overrides.");
                    }).detach();
                    return;
                }

                if (cmd_arg == "role") {
                    if (args.size() < 2) {
                        bot.send_message(msg.channel_id, "usage: `.jail role <%role|role_id>`");
                        return;
                    }
                    std::string role_query = helpers::clean_role_id(args[1]);
                    if (role_query.empty()) role_query = args[1];

                    auto server_opt = bot.get_server(msg.server_id);
                    if (!server_opt) {
                        bot.send_message(msg.channel_id, "failed to retrieve server settings.");
                        return;
                    }

                    std::string matched_role_id = "";
                    for (const auto& r : server_opt->roles) {
                        if (r.id == role_query || r.name == role_query) {
                            matched_role_id = r.id;
                            break;
                        }
                    }

                    if (matched_role_id.empty()) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Role not found on this server.");
                        return;
                    }

                    auto cfg = g_db->get_jail_config(msg.server_id).value_or(Database::JailConfig{msg.server_id, "", ""});
                    cfg.jail_role_id = matched_role_id;
                    g_db->save_jail_config(cfg);
                    bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Jail role set to **" + role_query + "**.");
                    return;
                }

                if (cmd_arg == "channel") {
                    if (args.size() < 2) {
                        bot.send_message(msg.channel_id, "usage: `.jail channel <#channel|channel_id>`");
                        return;
                    }
                    std::string chan_query = helpers::clean_channel_id(args[1]);
                    if (chan_query.empty()) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Invalid channel provided.");
                        return;
                    }

                    auto cfg = g_db->get_jail_config(msg.server_id).value_or(Database::JailConfig{msg.server_id, "", ""});
                    cfg.jail_channel_id = chan_query;
                    g_db->save_jail_config(cfg);
                    bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Jail channel set to <#" + chan_query + ">.");
                    return;
                }

                // Jailing member
                auto jail_cfg_opt = g_db->get_jail_config(msg.server_id);
                if (!jail_cfg_opt || jail_cfg_opt->jail_role_id.empty() || jail_cfg_opt->jail_channel_id.empty()) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Jail environment is not set up on this server. Run `!jail setup` first.");
                    return;
                }

                std::string target_query = cmd_arg;
                uint64_t duration = 0;
                std::string reason = "no reason provided";
                bool is_timed = false;

                if (args.size() > 1) {
                    uint64_t d = helpers::parse_duration(args[1]);
                    if (d > 0) {
                        duration = d;
                        is_timed = true;
                        if (args.size() > 2) {
                            reason = "";
                            for (size_t i = 2; i < args.size(); ++i) {
                                reason += args[i] + (i + 1 < args.size() ? " " : "");
                            }
                        }
                    } else {
                        reason = "";
                        for (size_t i = 1; i < args.size(); ++i) {
                            reason += args[i] + (i + 1 < args.size() ? " " : "");
                        }
                    }
                }

                helpers::resolve_user(bot, msg.server_id, target_query, [&bot, msg, reason, duration, is_timed, jail_cfg_opt](stoatpp::models::User target_user, stoatpp::models::Member target_member, bool success) {
                    if (!success) {
                        bot.send_message(msg.channel_id, "could not resolve target user.");
                        return;
                    }
                    if (target_member.id.empty()) {
                        bot.send_message(msg.channel_id, "error: that user is not in this server.");
                        return;
                    }

                    bot.fetch_member(msg.server_id, msg.author.id, [&bot, msg, target_member, reason, duration, is_timed, jail_cfg_opt, target_user](stoatpp::models::Member exec_member, bool exec_ok) {
                        if (!exec_ok) {
                            bot.send_message(msg.channel_id, "failed to verify executor member settings.");
                            return;
                        }

                        if (!helpers::check_hierarchy(bot, msg.server_id, exec_member, target_member)) {
                            bot.send_message(msg.channel_id, "hierarchy error: you cannot moderate this user.");
                            return;
                        }

                        auto existing_jail = g_db->get_active_jail(msg.server_id, target_user.id);
                        if (existing_jail) {
                            bot.send_message(msg.channel_id, "user is already jailed.");
                            return;
                        }

                        // Save original roles as comma-separated string
                        std::string original_roles_str = "";
                        for (size_t i = 0; i < target_member.roles.size(); ++i) {
                            original_roles_str += target_member.roles[i] + (i + 1 < target_member.roles.size() ? "," : "");
                        }

                        std::thread([&bot, msg, target_user, jail_cfg_opt, original_roles_str, duration, is_timed, reason]() {
                            nlohmann::json edit_fields;
                            edit_fields["roles"] = { jail_cfg_opt->jail_role_id };
                            auto edit_res = bot.rest().edit_member(msg.server_id, target_user.id, edit_fields);
                            if (!edit_res.success()) {
                                bot.send_message(msg.channel_id, "failed to restrict user roles: " + edit_res.error_message());
                                return;
                            }

                            auto now_unix = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                            auto expires_unix = is_timed ? (now_unix + duration) : 0;

                            Database::ActiveJail jail;
                            jail.server_id = msg.server_id;
                            jail.user_id = target_user.id;
                            jail.roles = original_roles_str;
                            jail.jailed_at = now_unix;
                            jail.expires_at = expires_unix;
                            g_db->add_active_jail(jail);

                            std::string duration_str = is_timed ? (std::to_string(duration) + " seconds") : "indefinitely";
                            std::string duration_msg = is_timed ? ("for " + std::to_string(duration) + " seconds") : "indefinitely";

                            std::unordered_map<std::string, std::string> tokens = {
                                {"{user}", "<@" + target_user.id + ">"},
                                {"{username}", target_user.username},
                                {"{reason}", reason},
                                {"{duration}", duration_str},
                                {"{duration_msg}", duration_msg},
                                {"{moderator}", "<@" + msg.author.id + ">"},
                                {"{modname}", msg.author.username}
                            };

                            // Send customized jail message to jail channel
                            std::string default_jail_msg = "<@" + target_user.id + "> you have been jailed for " + reason + ", " + duration_msg + ". The staff will speak to you soon.";
                            send_action_response(bot, msg.server_id, jail_cfg_opt->jail_channel_id, "jail", tokens, default_jail_msg);

                            // Send customized invoke confirmation to command channel
                            send_action_response(bot, msg.server_id, msg.channel_id, "jail_invoke", tokens, "successfully jailed **" + target_user.username + "**.");

                            // Log mod log
                            log_moderation_action(bot, msg.server_id, "Jail", msg.author.id, target_user.id, reason, "Duration: " + duration_str, msg.channel_id);
                        }).detach();
                    });
                });
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        bot.register_command({
            "unjail",
            {},
            "unjail a member, restoring their original roles.",
            "",
            {"<@user|id>", "[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling unjail...\n";

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::KickMembers)) {
                        bot.send_message(msg.channel_id, "permission error: you do not have the required permissions to use this command.");
                        return;
                    }
                }

                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "unjail <@user|id> [reason]`");
                    return;
                }

                std::string target_query = args[0];
                std::string reason = "no reason provided";
                if (args.size() > 1) {
                    reason = "";
                    for (size_t i = 1; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                helpers::resolve_user(bot, msg.server_id, target_query, [&bot, msg, reason](stoatpp::models::User target_user, stoatpp::models::Member target_member, bool success) {
                    if (!success) {
                        bot.send_message(msg.channel_id, "could not resolve target user.");
                        return;
                    }
                    if (target_member.id.empty()) {
                        bot.send_message(msg.channel_id, "error: that user is not in this server.");
                        return;
                    }

                    auto active_jail_opt = g_db->get_active_jail(msg.server_id, target_user.id);
                    if (!active_jail_opt) {
                        bot.send_message(msg.channel_id, "user is not jailed.");
                        return;
                    }

                    std::thread([&bot, msg, target_user, active_jail_opt, reason]() {
                        // 1. Restore original roles
                        std::vector<std::string> roles_to_restore;
                        std::stringstream ss(active_jail_opt->roles);
                        std::string r_id;
                        while (std::getline(ss, r_id, ',')) {
                            if (!r_id.empty()) roles_to_restore.push_back(r_id);
                        }

                        nlohmann::json edit_fields;
                        edit_fields["roles"] = roles_to_restore;
                        auto edit_res = bot.rest().edit_member(msg.server_id, target_user.id, edit_fields);
                        if (!edit_res.success()) {
                            bot.send_message(msg.channel_id, "failed to restore user roles: " + edit_res.error_message());
                            return;
                        }

                        // 2. Remove active jail record
                        g_db->remove_active_jail(msg.server_id, target_user.id);

                        // 3. Send unjail customized response
                        std::unordered_map<std::string, std::string> tokens = {
                            {"{user}", "<@" + target_user.id + ">"},
                            {"{username}", target_user.username},
                            {"{reason}", reason},
                            {"{moderator}", "<@" + msg.author.id + ">"},
                            {"{modname}", msg.author.username}
                        };
                        send_action_response(bot, msg.server_id, msg.channel_id, "unjail", tokens, "successfully unjailed **" + target_user.username + "**.");

                        // 4. Log to modlogs
                        log_moderation_action(bot, msg.server_id, "Unjail", msg.author.id, target_user.id, reason, "", msg.channel_id);
                    }).detach();
                });
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        bot.register_command({
            "purge",
            {"clear", "clean"},
            "bulk delete messages in the channel with optional filters.",
            "",
            {"[amount]", "[@user|bots|links|files|match <phrase>]", "[amount]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling smart purge...\n";
                enum class PurgeFilter { All, User, Bots, Links, Files, Match };
                PurgeFilter filter_mode = PurgeFilter::All;
                int amount = 10;
                std::string target_user_query = "";
                std::string match_keyword = "";

                if (!args.empty()) {
                    std::string first = args[0];
                    std::string first_lower = first;
                    std::transform(first_lower.begin(), first_lower.end(), first_lower.begin(), ::tolower);

                    if (first_lower == "bots" || first_lower == "bot") {
                        filter_mode = PurgeFilter::Bots;
                        if (args.size() > 1) {
                            try { amount = std::stoi(args[1]); } catch (...) {}
                        }
                    } else if (first_lower == "links" || first_lower == "link" || first_lower == "urls" || first_lower == "url") {
                        filter_mode = PurgeFilter::Links;
                        if (args.size() > 1) {
                            try { amount = std::stoi(args[1]); } catch (...) {}
                        }
                    } else if (first_lower == "files" || first_lower == "file" || first_lower == "media" || first_lower == "embeds" || first_lower == "images") {
                        filter_mode = PurgeFilter::Files;
                        if (args.size() > 1) {
                            try { amount = std::stoi(args[1]); } catch (...) {}
                        }
                    } else if (first_lower == "match" || first_lower == "contains") {
                        filter_mode = PurgeFilter::Match;
                        if (args.size() > 1) {
                            match_keyword = args[1];
                        }
                        if (args.size() > 2) {
                            try { amount = std::stoi(args[2]); } catch (...) {}
                        }
                    } else if (first_lower == "user") {
                        filter_mode = PurgeFilter::User;
                        if (args.size() > 1) {
                            target_user_query = args[1];
                        }
                        if (args.size() > 2) {
                            try { amount = std::stoi(args[2]); } catch (...) {}
                        }
                    } else {
                        try {
                            size_t pos;
                            int val = std::stoi(first, &pos);
                            if (pos == first.size()) {
                                amount = val;
                                if (args.size() > 1) {
                                    filter_mode = PurgeFilter::User;
                                    target_user_query = args[1];
                                }
                            } else {
                                filter_mode = PurgeFilter::User;
                                target_user_query = first;
                                if (args.size() > 1) {
                                    try { amount = std::stoi(args[1]); } catch (...) {}
                                }
                            }
                        } catch (...) {
                            filter_mode = PurgeFilter::User;
                            target_user_query = first;
                            if (args.size() > 1) {
                                try { amount = std::stoi(args[1]); } catch (...) {}
                            }
                        }
                    }
                }

                if (amount < 1 || amount > 100) {
                    bot.send_message(msg.channel_id, "amount must be between 1 and 100.");
                    return;
                }

                auto proceed_purge = [&bot, msg, amount, filter_mode, match_keyword](const std::string& target_user_id) {
                    stoatpp::models::MessageQuery query;
                    query.limit = (filter_mode == PurgeFilter::All) ? amount : 100;

                    std::thread([&bot, msg, amount, filter_mode, target_user_id, match_keyword, query]() {
                        auto res = bot.rest().get_messages(msg.channel_id, query);
                        if (!res.success() || !res.body.is_array()) {
                            bot.send_message(msg.channel_id, "failed to fetch messages for purge.");
                            return;
                        }

                        std::vector<std::string> ids;
                        for (const auto& item : res.body) {
                            auto m = stoatpp::models::Message::from_json(item);
                            if (m.raw.value("pinned", false)) {
                                continue;
                            }

                            bool matches = false;
                            if (filter_mode == PurgeFilter::All) {
                                matches = true;
                            } else if (filter_mode == PurgeFilter::User) {
                                matches = (m.author == target_user_id);
                            } else if (filter_mode == PurgeFilter::Bots) {
                                auto usr = bot.get_user(m.author);
                                matches = (usr && usr->bot) || m.raw.contains("masquerade") || m.raw.contains("webhook");
                            } else if (filter_mode == PurgeFilter::Links) {
                                if (m.content) {
                                    std::string s = *m.content;
                                    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
                                    matches = (s.find("http://") != std::string::npos || s.find("https://") != std::string::npos ||
                                               s.find("stoat.chat/") != std::string::npos || s.find("discord.gg/") != std::string::npos);
                                }
                            } else if (filter_mode == PurgeFilter::Files) {
                                matches = (!m.attachments.empty() || !m.embeds.empty());
                            } else if (filter_mode == PurgeFilter::Match) {
                                if (m.content && !match_keyword.empty()) {
                                    std::string s = *m.content;
                                    std::string q = match_keyword;
                                    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
                                    std::transform(q.begin(), q.end(), q.begin(), ::tolower);
                                    matches = (s.find(q) != std::string::npos);
                                }
                            }

                            if (matches) {
                                ids.push_back(m.id);
                                if (ids.size() >= static_cast<size_t>(amount)) {
                                    break;
                                }
                            }
                        }

                        if (ids.empty()) {
                            bot.send_message(msg.channel_id, "no matching messages found to delete.");
                            return;
                        }

                        auto del_res = bot.rest().delete_messages_bulk(msg.channel_id, ids);
                        if (del_res.success()) {
                            std::cout << "[bronx command] successfully purged " << ids.size() << " messages.\n";
                            std::unordered_map<std::string, std::string> tokens = {
                                {"{amount}", std::to_string(ids.size())},
                                {"{moderator}", "<@" + msg.author.id + ">"},
                                {"{modname}", msg.author.username}
                            };
                            send_action_response(bot, msg.server_id, msg.channel_id, "purge", tokens, "successfully purged " + std::to_string(ids.size()) + " messages.", 5);
                        } else {
                            bot.send_message(msg.channel_id, "failed to bulk delete messages: " + del_res.error_message());
                        }
                    }).detach();
                };

                if (filter_mode == PurgeFilter::User && !target_user_query.empty()) {
                    helpers::resolve_user(bot, msg.server_id, target_user_query, [proceed_purge, &bot, msg](stoatpp::models::User user, stoatpp::models::Member, bool success) {
                        if (!success) {
                            bot.send_message(msg.channel_id, "could not resolve target user for purge.");
                            return;
                        }
                        proceed_purge(user.id);
                    });
                } else {
                    proceed_purge("");
                }
            },
            "Moderation",
            stoatpp::permissions::ManageMessages
        });

        auto resolve_lock_target = [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args, size_t& reason_start_idx) -> std::string {
            reason_start_idx = 0;
            if (!args.empty()) {
                std::string cand = helpers::clean_channel_id(args[0]);
                if (!cand.empty() && cand.size() == 26) {
                    auto srv = bot.get_server(msg.server_id);
                    auto ch = bot.get_channel(cand);
                    bool in_server = (srv && std::find(srv->channels.begin(), srv->channels.end(), cand) != srv->channels.end());
                    if (ch || in_server) {
                        reason_start_idx = 1;
                        return cand;
                    }
                }
            }
            return msg.channel_id;
        };

        bot.register_command({
            "lock",
            {},
            "lock a channel, preventing @everyone from sending messages.",
            "[#channel] [reason]",
            {"[#channel]", "[reason]"},
            [resolve_lock_target](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling lock...\n";
                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::ManageChannels) &&
                        !bot.has_permission(*server, *mem_opt, stoatpp::permissions::ManageServer)) {
                        bot.send_message(msg.channel_id, "permission error: you need Manage Channels or Manage Server permission to lock a channel.");
                        return;
                    }
                }

                size_t reason_idx = 0;
                std::string target_channel = resolve_lock_target(bot, msg, args, reason_idx);

                std::string reason = "no reason provided";
                if (args.size() > reason_idx) {
                    reason = "";
                    for (size_t i = reason_idx; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                std::thread([&bot, msg, target_channel, reason]() {
                    int64_t deny_mask = stoatpp::permissions::SendMessages | stoatpp::permissions::AddReactions;
                    auto res = bot.rest().set_channel_default_permission(target_channel, deny_mask);
                    if (res.success()) {
                        log_moderation_action(bot, msg.server_id, "Lock", msg.author.id, target_channel, reason, "", msg.channel_id);
                        bot.send_message(msg.channel_id, "🔒 **Channel Locked** (<#" + target_channel + ">). Default message sending and reactions disabled.\n*Reason: " + reason + "*");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to lock <#" + target_channel + ">: " + res.error_message());
                    }
                }).detach();
            },
            "Moderation",
            stoatpp::permissions::ManageChannels
        });

        bot.register_command({
            "unlock",
            {},
            "unlock a channel, restoring message permissions.",
            "[#channel]",
            {"[#channel]"},
            [resolve_lock_target](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling unlock...\n";
                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::ManageChannels) &&
                        !bot.has_permission(*server, *mem_opt, stoatpp::permissions::ManageServer)) {
                        bot.send_message(msg.channel_id, "permission error: you need Manage Channels or Manage Server permission to unlock a channel.");
                        return;
                    }
                }

                size_t dummy_idx = 0;
                std::string target_channel = resolve_lock_target(bot, msg, args, dummy_idx);

                std::thread([&bot, msg, target_channel]() {
                    auto res = bot.rest().delete_channel_permission(target_channel, "default");
                    if (res.success()) {
                        log_moderation_action(bot, msg.server_id, "Unlock", msg.author.id, target_channel, "", "", msg.channel_id);
                        bot.send_message(msg.channel_id, "🔓 **Channel Unlocked** (<#" + target_channel + ">). Default permissions restored.");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to unlock <#" + target_channel + ">: " + res.error_message());
                    }
                }).detach();
            },
            "Moderation",
            stoatpp::permissions::ManageChannels
        });

        bot.register_command({
            "lockdown",
            {},
            "lock all channels across the server (emergency lockdown).",
            "[reason]",
            {"[reason]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling lockdown...\n";
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                auto server = bot.get_server(msg.server_id);
                if (!server) {
                    bot.send_message(msg.channel_id, "failed to fetch server info.");
                    return;
                }
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (mem_opt && !bot.has_permission(*server, *mem_opt, stoatpp::permissions::ManageServer)) {
                    bot.send_message(msg.channel_id, "permission error: you need Manage Server permission to initiate a server lockdown.");
                    return;
                }

                std::string reason = "no reason provided";
                if (!args.empty()) {
                    reason = "";
                    for (size_t i = 0; i < args.size(); ++i) {
                        reason += args[i] + (i + 1 < args.size() ? " " : "");
                    }
                }

                auto channels = server->channels;
                std::thread([&bot, msg, channels, reason]() {
                    int64_t deny_mask = stoatpp::permissions::SendMessages | stoatpp::permissions::AddReactions;
                    int locked_count = 0;
                    for (const auto& ch_id : channels) {
                        auto res = bot.rest().set_channel_default_permission(ch_id, deny_mask);
                        if (res.success()) locked_count++;
                    }
                    log_moderation_action(bot, msg.server_id, "Lockdown", msg.author.id, msg.server_id, reason, std::to_string(locked_count) + " channels", msg.channel_id);
                    bot.send_message(msg.channel_id, "🚨 **Server Lockdown Activated.** Locked **" + std::to_string(locked_count) + "/" + std::to_string(channels.size()) + "** channels.\n*Reason: " + reason + "*");
                }).detach();
            },
            "Moderation",
            stoatpp::permissions::ManageServer
        });

        bot.register_command({
            "unlockdown",
            {},
            "unlock all channels across the server after a lockdown.",
            "",
            {},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>&) {
                std::cout << "[bronx command] handling unlockdown...\n";
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                auto server = bot.get_server(msg.server_id);
                if (!server) {
                    bot.send_message(msg.channel_id, "failed to fetch server info.");
                    return;
                }
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (mem_opt && !bot.has_permission(*server, *mem_opt, stoatpp::permissions::ManageServer)) {
                    bot.send_message(msg.channel_id, "permission error: you need Manage Server permission to lift a server lockdown.");
                    return;
                }

                auto channels = server->channels;
                std::thread([&bot, msg, channels]() {
                    int unlocked_count = 0;
                    for (const auto& ch_id : channels) {
                        auto res = bot.rest().delete_channel_permission(ch_id, "default");
                        if (res.success()) unlocked_count++;
                    }
                    log_moderation_action(bot, msg.server_id, "Unlockdown", msg.author.id, msg.server_id, "", std::to_string(unlocked_count) + " channels", msg.channel_id);
                    bot.send_message(msg.channel_id, "🔓 **Server Lockdown Lifted.** Restored permissions across **" + std::to_string(unlocked_count) + "/" + std::to_string(channels.size()) + "** channels.");
                }).detach();
            },
            "Moderation",
            stoatpp::permissions::ManageServer
        });

        bot.register_command({
            "category",
            {"catperms", "cat"},
            "bulk-edit channel permissions across an entire category using quick presets.",
            "<list|private|readonly|lock|unlock|reset> <category> [| role1, role2...]",
            {"<action>", "[category]", "[roles...]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling category...\n";
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }

                auto server = bot.get_server(msg.server_id);
                auto mem_opt = bot.get_member(msg.server_id, msg.author.id);
                if (server && mem_opt) {
                    if (!bot.has_permission(*server, *mem_opt, stoatpp::permissions::ManagePermissions)) {
                        bot.send_message(msg.channel_id, "permission error: you need Manage Permissions to bulk-edit category permissions.");
                        return;
                    }
                }

                auto to_lower = [](std::string s) {
                    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    return s;
                };
                auto trim = [](std::string s) {
                    size_t start = s.find_first_not_of(" \t\r\n");
                    if (start == std::string::npos) return std::string();
                    size_t end = s.find_last_not_of(" \t\r\n");
                    return s.substr(start, end - start + 1);
                };

                auto send_usage = [&]() {
                    std::string p = msg.prefix;
                    stoatpp::models::MessagePayload payload;
                    stoatpp::models::Embed embed;
                    embed.set_title("🗂️ Category Bulk Permissions");
                    embed.set_colour(0x4eb3ec);
                    embed.set_description(
                        "Apply permission presets to every channel inside a category at once.\n\n"
                        "**Subcommands:**\n"
                        "• `" + p + "category list` — list all categories and their channel counts\n"
                        "• `" + p + "category private <category> [| role1, role2...]` — hide all channels from `@everyone` and allow only the listed role(s) to view\n"
                        "• `" + p + "category readonly <category> [| role1, role2...]` — let everyone view, deny `@everyone` sending messages, and allow listed role(s) to send\n"
                        "• `" + p + "category lock <category>` — deny `@everyone` from sending messages & adding reactions (preserves visibility)\n"
                        "• `" + p + "category unlock <category>` — lift send/reaction lock on `@everyone`\n"
                        "• `" + p + "category reset <category> [| role1, role2...]` — clear all permission overrides (or only for listed roles / `default`)\n\n"
                        "**Examples:**\n"
                        "• `" + p + "category private Moderation | See Actions`\n"
                        "• `" + p + "category readonly Information | Moderation, Developer`\n"
                        "• `" + p + "category lock General`\n"
                        "• `" + p + "category reset Information`"
                    );
                    payload.add_embed(embed);
                    bot.send_message(msg.channel_id, payload);
                };

                if (args.empty()) {
                    send_usage();
                    return;
                }

                std::string action = to_lower(args[0]);
                if (action == "help" || action == "?") {
                    send_usage();
                    return;
                }
                if (action == "restrict" || action == "hide") action = "private";
                else if (action == "ro" || action == "announce" || action == "info" || action == "read-only") action = "readonly";
                else if (action == "clear") action = "reset";

                if (action != "list" && action != "private" && action != "readonly" &&
                    action != "lock" && action != "unlock" && action != "reset") {
                    bot.send_message(msg.channel_id, bronx::emj_warning + " Unknown subcommand `" + args[0] + "`. Use `" + msg.prefix + "category` to see available presets.");
                    return;
                }

                // Extract raw text after the subcommand so multi-word category & role names are preserved
                std::string raw_rest;
                {
                    std::string content = msg.content;
                    size_t pos = msg.prefix.size();
                    // Skip command name
                    while (pos < content.size() && std::isspace(static_cast<unsigned char>(content[pos]))) pos++;
                    while (pos < content.size() && !std::isspace(static_cast<unsigned char>(content[pos]))) pos++;
                    // Skip whitespace before subcommand
                    while (pos < content.size() && std::isspace(static_cast<unsigned char>(content[pos]))) pos++;
                    // Skip subcommand
                    while (pos < content.size() && !std::isspace(static_cast<unsigned char>(content[pos]))) pos++;
                    if (pos < content.size()) raw_rest = trim(content.substr(pos));
                }

                if (action != "list" && raw_rest.empty()) {
                    bot.send_message(msg.channel_id, "usage: `" + msg.prefix + "category " + action + " <category>" +
                        ((action == "private" || action == "readonly" || action == "reset") ? " [| role1, role2...]" : "") + "`");
                    return;
                }

                std::thread([&bot, msg, action, raw_rest, to_lower, trim]() {
                    // Fetch fresh server object so categories and roles are up to date
                    auto srv_res = bot.rest().get_server(msg.server_id);
                    if (!srv_res.success() || !srv_res.body.is_object()) {
                        bot.send_message(msg.channel_id, bronx::emj_warning + " Failed to fetch server information: " + srv_res.error_message());
                        return;
                    }

                    stoatpp::models::Server srv = stoatpp::models::Server::from_json(srv_res.body);

                    struct CategoryInfo {
                        std::string id;
                        std::string title;
                        std::vector<std::string> channels;
                    };
                    std::vector<CategoryInfo> categories;
                    if (srv_res.body.contains("categories") && srv_res.body["categories"].is_array()) {
                        for (const auto& c : srv_res.body["categories"]) {
                            if (!c.is_object()) continue;
                            CategoryInfo info;
                            if (c.contains("id") && c["id"].is_string()) info.id = c["id"].get<std::string>();
                            if (c.contains("title") && c["title"].is_string()) info.title = c["title"].get<std::string>();
                            if (c.contains("channels") && c["channels"].is_array()) {
                                for (const auto& ch : c["channels"]) {
                                    if (ch.is_string()) info.channels.push_back(ch.get<std::string>());
                                }
                            }
                            categories.push_back(std::move(info));
                        }
                    }

                    if (action == "list") {
                        stoatpp::models::MessagePayload payload;
                        stoatpp::models::Embed embed;
                        embed.set_title("🗂️ Server Categories (" + std::to_string(categories.size()) + ")");
                        embed.set_colour(0x4eb3ec);
                        if (categories.empty()) {
                            embed.set_description("*This server has no channel categories.*");
                        } else {
                            std::string desc;
                            for (const auto& cat : categories) {
                                desc += "• **" + (cat.title.empty() ? "(untitled)" : cat.title) + "** — "
                                      + std::to_string(cat.channels.size()) + " channel" + (cat.channels.size() == 1 ? "" : "s")
                                      + " (`" + cat.id + "`)\n";
                            }
                            embed.set_description(desc);
                        }
                        payload.add_embed(embed);
                        bot.send_message(msg.channel_id, payload);
                        return;
                    }

                    if (categories.empty()) {
                        bot.send_message(msg.channel_id, bronx::emj_warning + " This server has no channel categories.");
                        return;
                    }

                    // Parse category query and optional roles string
                    std::string cat_query;
                    std::string roles_raw;

                    auto find_category = [&](const std::string& q) -> const CategoryInfo* {
                        std::string ql = to_lower(trim(q));
                        if (ql.empty()) return nullptr;
                        for (const auto& cat : categories) {
                            if (cat.id == q || to_lower(cat.title) == ql) return &cat;
                        }
                        for (const auto& cat : categories) {
                            if (to_lower(cat.title).find(ql) != std::string::npos) return &cat;
                        }
                        return nullptr;
                    };

                    const CategoryInfo* matched_cat = nullptr;
                    size_t pipe_pos = raw_rest.find('|');
                    if (pipe_pos != std::string::npos) {
                        cat_query = trim(raw_rest.substr(0, pipe_pos));
                        roles_raw = trim(raw_rest.substr(pipe_pos + 1));
                        if (cat_query.size() >= 2 && cat_query.front() == '"' && cat_query.back() == '"') {
                            cat_query = trim(cat_query.substr(1, cat_query.size() - 2));
                        }
                        matched_cat = find_category(cat_query);
                    } else if (!raw_rest.empty() && raw_rest.front() == '"') {
                        size_t close_q = raw_rest.find('"', 1);
                        if (close_q != std::string::npos) {
                            cat_query = trim(raw_rest.substr(1, close_q - 1));
                            roles_raw = trim(raw_rest.substr(close_q + 1));
                            matched_cat = find_category(cat_query);
                        }
                    } else if (action == "lock" || action == "unlock") {
                        cat_query = raw_rest;
                        matched_cat = find_category(cat_query);
                    } else {
                        // Try matching the longest existing category title/ID prefix (case-insensitive)
                        std::string raw_lower = to_lower(raw_rest);
                        size_t best_len = 0;
                        for (const auto& cat : categories) {
                            std::string tl = to_lower(cat.title);
                            if (!tl.empty() && raw_lower.rfind(tl, 0) == 0 &&
                                (raw_rest.size() == tl.size() || std::isspace(static_cast<unsigned char>(raw_rest[tl.size()])))) {
                                if (tl.size() > best_len) {
                                    best_len = tl.size();
                                    matched_cat = &cat;
                                }
                            }
                            if (!cat.id.empty() && raw_rest.rfind(cat.id, 0) == 0 &&
                                (raw_rest.size() == cat.id.size() || std::isspace(static_cast<unsigned char>(raw_rest[cat.id.size()])))) {
                                if (cat.id.size() > best_len) {
                                    best_len = cat.id.size();
                                    matched_cat = &cat;
                                }
                            }
                        }
                        if (matched_cat) {
                            cat_query = raw_rest.substr(0, best_len);
                            roles_raw = trim(raw_rest.substr(best_len));
                        } else {
                            // Fallback: first whitespace token is category, rest is roles
                            size_t sp = raw_rest.find_first_of(" \t");
                            if (sp == std::string::npos) {
                                cat_query = raw_rest;
                            } else {
                                cat_query = raw_rest.substr(0, sp);
                                roles_raw = trim(raw_rest.substr(sp + 1));
                            }
                            matched_cat = find_category(cat_query);
                        }
                    }

                    if (!matched_cat) {
                        bot.send_message(msg.channel_id, bronx::emj_warning + " Could not find category `" + cat_query + "`. Run `" + msg.prefix + "category list` to see available categories.");
                        return;
                    }

                    if (matched_cat->channels.empty()) {
                        bot.send_message(msg.channel_id, bronx::emj_warning + " Category **" + matched_cat->title + "** has no channels to edit.");
                        return;
                    }

                    // Resolve role list (supports mentions <%id>/<@&id>, IDs, quoted names, comma-separated names, or single multi-word name)
                    auto strip_role_mention = [&](std::string s) {
                        s = trim(s);
                        if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = trim(s.substr(1, s.size() - 2));
                        if (s.rfind("<%", 0) == 0 && s.back() == '>') s = s.substr(2, s.size() - 3);
                        else if (s.rfind("<@&", 0) == 0 && s.back() == '>') s = s.substr(3, s.size() - 4);
                        else if (s.rfind("<@", 0) == 0 && s.back() == '>') s = s.substr(2, s.size() - 3);
                        return trim(s);
                    };

                    auto resolve_single_role = [&](const std::string& token, std::string& out_id, std::string& out_name) -> bool {
                        std::string clean = strip_role_mention(token);
                        if (clean.empty()) return false;
                        std::string cl = to_lower(clean);
                        if (action == "reset" && (cl == "default" || cl == "@everyone" || cl == "everyone")) {
                            out_id = "default";
                            out_name = "@everyone";
                            return true;
                        }
                        for (const auto& r : srv.roles) {
                            if (r.id == clean || to_lower(r.name) == cl) {
                                out_id = r.id;
                                out_name = r.name;
                                return true;
                            }
                        }
                        for (const auto& r : srv.roles) {
                            if (to_lower(r.name).find(cl) != std::string::npos) {
                                out_id = r.id;
                                out_name = r.name;
                                return true;
                            }
                        }
                        return false;
                    };

                    std::vector<std::pair<std::string, std::string>> target_roles; // (id, name)
                    std::vector<std::string> unresolved_roles;
                    auto add_unique_role = [&](const std::string& id, const std::string& name) {
                        for (const auto& existing : target_roles) {
                            if (existing.first == id) return;
                        }
                        target_roles.emplace_back(id, name);
                    };

                    if (!roles_raw.empty()) {
                        if (roles_raw.find(',') != std::string::npos) {
                            std::stringstream ss(roles_raw);
                            std::string item;
                            while (std::getline(ss, item, ',')) {
                                item = trim(item);
                                if (item.empty()) continue;
                                std::string rid, rname;
                                if (resolve_single_role(item, rid, rname)) add_unique_role(rid, rname);
                                else unresolved_roles.push_back(item);
                            }
                        } else {
                            // First try the whole roles string as a single role (e.g., "See Actions")
                            std::string rid, rname;
                            if (roles_raw.find('"') == std::string::npos && resolve_single_role(roles_raw, rid, rname)) {
                                add_unique_role(rid, rname);
                            } else {
                                // Tokenize respecting double quotes
                                std::vector<std::string> tokens;
                                size_t i = 0;
                                while (i < roles_raw.size()) {
                                    while (i < roles_raw.size() && std::isspace(static_cast<unsigned char>(roles_raw[i]))) i++;
                                    if (i >= roles_raw.size()) break;
                                    if (roles_raw[i] == '"') {
                                        size_t end_q = roles_raw.find('"', i + 1);
                                        if (end_q == std::string::npos) {
                                            tokens.push_back(roles_raw.substr(i + 1));
                                            break;
                                        }
                                        tokens.push_back(roles_raw.substr(i + 1, end_q - i - 1));
                                        i = end_q + 1;
                                    } else {
                                        size_t end_w = i;
                                        while (end_w < roles_raw.size() && !std::isspace(static_cast<unsigned char>(roles_raw[end_w]))) end_w++;
                                        tokens.push_back(roles_raw.substr(i, end_w - i));
                                        i = end_w;
                                    }
                                }
                                for (const auto& tok : tokens) {
                                    std::string id2, name2;
                                    if (resolve_single_role(tok, id2, name2)) add_unique_role(id2, name2);
                                    else unresolved_roles.push_back(tok);
                                }
                            }
                        }
                    }

                    if (!unresolved_roles.empty()) {
                        std::string bad;
                        for (size_t i = 0; i < unresolved_roles.size(); ++i) {
                            bad += "`" + unresolved_roles[i] + "`" + (i + 1 < unresolved_roles.size() ? ", " : "");
                        }
                        bot.send_message(msg.channel_id, bronx::emj_warning + " Could not find role(s): " + bad + ". Tip: separate multiple roles with commas (e.g. `Role A, Role B`).");
                        return;
                    }

                    auto parse_override = [](const nlohmann::json& j) -> std::pair<int64_t, int64_t> {
                        int64_t a = 0, d = 0;
                        if (j.is_object()) {
                            if (j.contains("a") && j["a"].is_number()) a = j["a"].get<int64_t>();
                            else if (j.contains("allow") && j["allow"].is_number()) a = j["allow"].get<int64_t>();
                            if (j.contains("d") && j["d"].is_number()) d = j["d"].get<int64_t>();
                            else if (j.contains("deny") && j["deny"].is_number()) d = j["deny"].get<int64_t>();
                        }
                        return {a, d};
                    };

                    // Fetch fresh invoker member and enforce permission & role-hierarchy rules
                    bool is_owner = (srv.owner == msg.author.id);
                    stoatpp::models::Member invoker_member;
                    invoker_member.id = msg.author.id;
                    if (!is_owner) {
                        auto inv_res = bot.rest().get_server_member(msg.server_id, msg.author.id);
                        if (inv_res.success() && inv_res.body.is_object()) {
                            invoker_member = stoatpp::models::Member::from_json(inv_res.body);
                        } else if (auto cached_m = bot.get_member(msg.server_id, msg.author.id)) {
                            invoker_member = *cached_m;
                        } else {
                            bot.send_message(msg.channel_id, bronx::emj_warning + " Could not verify your server permissions.");
                            return;
                        }
                    }

                    // Sort invoker's roles from lowest priority (largest rank) to highest priority (smallest rank)
                    std::vector<const stoatpp::models::Role*> invoker_roles;
                    if (!is_owner) {
                        for (const auto& rid : invoker_member.roles) {
                            for (const auto& r : srv.roles) {
                                if (r.id == rid) {
                                    invoker_roles.push_back(&r);
                                    break;
                                }
                            }
                        }
                        std::sort(invoker_roles.begin(), invoker_roles.end(),
                            [](const stoatpp::models::Role* a, const stoatpp::models::Role* b) {
                                return a->rank > b->rank;
                            });
                    }

                    int invoker_highest_rank = is_owner ? -1 : srv.get_highest_rank(invoker_member);

                    auto compute_server_perms = [&]() -> int64_t {
                        if (is_owner) return ~static_cast<int64_t>(0);
                        int64_t perms = 0;
                        if (srv.raw.contains("default_permissions")) {
                            const auto& dp = srv.raw["default_permissions"];
                            if (dp.is_number()) perms = dp.get<int64_t>();
                            else if (dp.is_object() && dp.contains("server") && dp["server"].is_number()) perms = dp["server"].get<int64_t>();
                        }
                        for (const auto* r : invoker_roles) {
                            auto [ra, rd] = parse_override(r->permissions);
                            perms |= ra;
                            perms &= ~rd;
                        }
                        return perms;
                    };

                    int64_t invoker_server_perms = compute_server_perms();

                    auto compute_channel_perms = [&](const nlohmann::json& ch_body) -> int64_t {
                        if (is_owner) return ~static_cast<int64_t>(0);
                        int64_t perms = invoker_server_perms;
                        if (ch_body.contains("default_permissions")) {
                            auto [da, dd] = parse_override(ch_body["default_permissions"]);
                            perms |= da;
                            perms &= ~dd;
                        }
                        if (ch_body.contains("role_permissions") && ch_body["role_permissions"].is_object()) {
                            const auto& rp = ch_body["role_permissions"];
                            for (const auto* r : invoker_roles) {
                                if (rp.contains(r->id)) {
                                    auto [ra, rd] = parse_override(rp[r->id]);
                                    perms |= ra;
                                    perms &= ~rd;
                                }
                            }
                        }
                        return perms;
                    };

                    auto get_role_rank = [&](const std::string& rid) -> int {
                        for (const auto& r : srv.roles) {
                            if (r.id == rid) return r.rank;
                        }
                        return 999999;
                    };

                    // Reject targeting roles equal to or higher than the invoker's highest role
                    if (!is_owner && !target_roles.empty()) {
                        std::vector<std::string> blocked_roles;
                        for (const auto& [rid, rname] : target_roles) {
                            if (rid == "default") continue;
                            if (get_role_rank(rid) <= invoker_highest_rank) {
                                blocked_roles.push_back(rname);
                            }
                        }
                        if (!blocked_roles.empty()) {
                            std::string list_str;
                            for (size_t i = 0; i < blocked_roles.size(); ++i) {
                                list_str += "**" + blocked_roles[i] + "**" + (i + 1 < blocked_roles.size() ? ", " : "");
                            }
                            bot.send_message(msg.channel_id, bronx::emj_warning + " Role hierarchy error: you cannot manage permissions for role(s) equal to or higher than your highest role (" + list_str + ").");
                            return;
                        }
                    }

                    // Determine the permission bits modified by this preset
                    int64_t preset_required_bits = 0;
                    if (action == "private") {
                        preset_required_bits = stoatpp::permissions::ViewChannel | stoatpp::permissions::ReadMessageHistory;
                    } else if (action == "readonly") {
                        preset_required_bits = stoatpp::permissions::ViewChannel | stoatpp::permissions::SendMessages;
                    } else if (action == "lock" || action == "unlock") {
                        preset_required_bits = stoatpp::permissions::SendMessages | stoatpp::permissions::AddReactions;
                    }

                    int updated_channels = 0;
                    int skipped_perm_channels = 0;
                    int failed_channels = 0;
                    std::string last_error;

                    for (const auto& ch_id : matched_cat->channels) {
                        bool ch_ok = true;
                        nlohmann::json ch_body = nlohmann::json::object();
                        auto ch_res = bot.rest().get_channel(ch_id);
                        if (ch_res.success() && ch_res.body.is_object()) {
                            ch_body = ch_res.body;
                        }

                        auto get_default_ov = [&]() -> std::pair<int64_t, int64_t> {
                            if (ch_body.contains("default_permissions")) return parse_override(ch_body["default_permissions"]);
                            return {0, 0};
                        };
                        auto get_role_ov = [&](const std::string& rid) -> std::pair<int64_t, int64_t> {
                            if (ch_body.contains("role_permissions") && ch_body["role_permissions"].is_object() &&
                                ch_body["role_permissions"].contains(rid)) {
                                return parse_override(ch_body["role_permissions"][rid]);
                            }
                            return {0, 0};
                        };

                        // Only allow managing permissions the invoker actually has on this channel
                        int64_t invoker_ch_perms = compute_channel_perms(ch_body);
                        if (!is_owner) {
                            int64_t must_have = stoatpp::permissions::ManagePermissions | stoatpp::permissions::ViewChannel | preset_required_bits;
                            if ((invoker_ch_perms & must_have) != must_have) {
                                skipped_perm_channels++;
                                continue;
                            }
                        }

                        if (action == "private") {
                            auto [da, dd] = get_default_ov();
                            da &= ~stoatpp::permissions::ViewChannel;
                            dd |= stoatpp::permissions::ViewChannel;
                            auto r1 = bot.rest().set_channel_permission(ch_id, "default", da, dd);
                            if (!r1.success()) { ch_ok = false; last_error = r1.error_message(); }
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));

                            int64_t view_mask = stoatpp::permissions::ViewChannel | stoatpp::permissions::ReadMessageHistory;
                            for (const auto& [rid, rname] : target_roles) {
                                auto [ra, rd] = get_role_ov(rid);
                                ra |= view_mask;
                                rd &= ~view_mask;
                                auto r2 = bot.rest().set_channel_permission(ch_id, rid, ra, rd);
                                if (!r2.success()) { ch_ok = false; last_error = r2.error_message(); }
                                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                            }
                        } else if (action == "readonly") {
                            auto [da, dd] = get_default_ov();
                            da &= ~stoatpp::permissions::SendMessages;
                            dd &= ~stoatpp::permissions::ViewChannel;
                            dd |= stoatpp::permissions::SendMessages;
                            auto r1 = bot.rest().set_channel_permission(ch_id, "default", da, dd);
                            if (!r1.success()) { ch_ok = false; last_error = r1.error_message(); }
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));

                            int64_t write_mask = stoatpp::permissions::ViewChannel | stoatpp::permissions::SendMessages;
                            for (const auto& [rid, rname] : target_roles) {
                                auto [ra, rd] = get_role_ov(rid);
                                ra |= write_mask;
                                rd &= ~write_mask;
                                auto r2 = bot.rest().set_channel_permission(ch_id, rid, ra, rd);
                                if (!r2.success()) { ch_ok = false; last_error = r2.error_message(); }
                                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                            }
                        } else if (action == "lock") {
                            int64_t lock_mask = stoatpp::permissions::SendMessages | stoatpp::permissions::AddReactions;
                            auto [da, dd] = get_default_ov();
                            da &= ~lock_mask;
                            dd |= lock_mask;
                            auto r1 = bot.rest().set_channel_permission(ch_id, "default", da, dd);
                            if (!r1.success()) { ch_ok = false; last_error = r1.error_message(); }
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        } else if (action == "unlock") {
                            int64_t lock_mask = stoatpp::permissions::SendMessages | stoatpp::permissions::AddReactions;
                            auto [da, dd] = get_default_ov();
                            dd &= ~lock_mask;
                            stoatpp::rest_client::Response r1;
                            if (da == 0 && dd == 0) {
                                r1 = bot.rest().delete_channel_permission(ch_id, "default");
                            } else {
                                r1 = bot.rest().set_channel_permission(ch_id, "default", da, dd);
                            }
                            if (!r1.success()) { ch_ok = false; last_error = r1.error_message(); }
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        } else if (action == "reset") {
                            bool any_skipped_override = false;
                            if (!target_roles.empty()) {
                                for (const auto& [rid, rname] : target_roles) {
                                    auto [oa, od] = (rid == "default") ? get_default_ov() : get_role_ov(rid);
                                    int64_t touched = oa | od;
                                    if (!is_owner && (invoker_ch_perms & touched) != touched) {
                                        any_skipped_override = true;
                                        continue;
                                    }
                                    auto r1 = bot.rest().delete_channel_permission(ch_id, rid);
                                    if (!r1.success() && r1.status_code != 404) { ch_ok = false; last_error = r1.error_message(); }
                                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                                }
                            } else {
                                if (ch_body.contains("default_permissions") && !ch_body["default_permissions"].is_null()) {
                                    auto [da, dd] = get_default_ov();
                                    int64_t touched = da | dd;
                                    if (!is_owner && (invoker_ch_perms & touched) != touched) {
                                        any_skipped_override = true;
                                    } else {
                                        auto r1 = bot.rest().delete_channel_permission(ch_id, "default");
                                        if (!r1.success() && r1.status_code != 404) { ch_ok = false; last_error = r1.error_message(); }
                                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                                    }
                                }
                                if (ch_body.contains("role_permissions") && ch_body["role_permissions"].is_object()) {
                                    for (auto& [rid, val] : ch_body["role_permissions"].items()) {
                                        auto [ra, rd] = parse_override(val);
                                        int64_t touched = ra | rd;
                                        if (!is_owner && (get_role_rank(rid) <= invoker_highest_rank || (invoker_ch_perms & touched) != touched)) {
                                            any_skipped_override = true;
                                            continue;
                                        }
                                        auto r2 = bot.rest().delete_channel_permission(ch_id, rid);
                                        if (!r2.success() && r2.status_code != 404) { ch_ok = false; last_error = r2.error_message(); }
                                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                                    }
                                }
                            }
                            if (any_skipped_override && ch_ok) {
                                skipped_perm_channels++;
                            }
                        }

                        if (ch_ok) updated_channels++;
                        else failed_channels++;
                    }

                    std::string role_summary;
                    for (size_t i = 0; i < target_roles.size(); ++i) {
                        role_summary += "**" + target_roles[i].second + "**" + (i + 1 < target_roles.size() ? ", " : "");
                    }

                    std::string action_desc;
                    if (action == "private") {
                        action_desc = "🔒 Set **" + matched_cat->title + "** to **private**" +
                            (role_summary.empty() ? " (hidden from `@everyone`)." : " (visible to " + role_summary + ").");
                    } else if (action == "readonly") {
                        action_desc = "📢 Set **" + matched_cat->title + "** to **read-only**" +
                            (role_summary.empty() ? " (viewable by everyone, sending disabled for `@everyone`)." : " (viewable by everyone; sending allowed for " + role_summary + ").");
                    } else if (action == "lock") {
                        action_desc = "🔒 Locked **" + matched_cat->title + "** (disabled sending & reactions for `@everyone`).";
                    } else if (action == "unlock") {
                        action_desc = "🔓 Unlocked **" + matched_cat->title + "** (restored sending & reactions for `@everyone`).";
                    } else if (action == "reset") {
                        action_desc = "🧹 Reset permission overrides in **" + matched_cat->title + "**" +
                            (role_summary.empty() ? " (cleared default & all role overrides)." : " for " + role_summary + ".");
                    }

                    std::string summary = action_desc + "\nUpdated **" + std::to_string(updated_channels) + "/" +
                        std::to_string(matched_cat->channels.size()) + "** channels.";
                    if (skipped_perm_channels > 0) {
                        summary += "\n" + bronx::emj_warning + " Skipped **" + std::to_string(skipped_perm_channels) +
                            "** channel(s)/override(s) containing permissions you do not hold (or roles equal to/above yours).";
                    }
                    if (failed_channels > 0) {
                        summary += "\n" + bronx::emj_warning + " " + std::to_string(failed_channels) + " channel(s) had errors" +
                            (last_error.empty() ? "." : ": " + last_error);
                    }

                    log_moderation_action(bot, msg.server_id, "Category:" + action, msg.author.id, matched_cat->id,
                        matched_cat->title, std::to_string(updated_channels) + "/" + std::to_string(matched_cat->channels.size()) + " channels", msg.channel_id);
                    bot.send_message(msg.channel_id, summary);
                }).detach();
            },
            "Moderation",
            stoatpp::permissions::ManagePermissions
        });
        bot.register_command({
            "pin",
            {},
            "pin a message in this channel. reply to a message or provide its id.",
            "",
            {"[message_id]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling pin...\n";

                // Prefer a message ID supplied as an argument, otherwise use the replied-to message
                std::string target_id;
                if (!args.empty()) {
                    target_id = args[0];
                } else if (!msg.replies.empty()) {
                    target_id = msg.replies[0];
                }

                if (target_id.empty()) {
                    bot.send_message(msg.channel_id, "usage: reply to a message or provide a message id: `pin <message_id>`");
                    return;
                }

                bot.pin_message(msg.channel_id, target_id, [&bot, msg, target_id](bool success) {
                    if (success) {
                        bot.send_message(msg.channel_id, "📌 message pinned.");
                    } else {
                        bot.send_message(msg.channel_id, "failed to pin message. do i have the manage messages permission?");
                    }
                });
            },
            "Moderation",
            stoatpp::permissions::ManageMessages
        });

        bot.register_command({
            "unpin",
            {},
            "unpin a message in this channel. reply to a message or provide its id.",
            "",
            {"[message_id]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling unpin...\n";

                std::string target_id;
                if (!args.empty()) {
                    target_id = args[0];
                } else if (!msg.replies.empty()) {
                    target_id = msg.replies[0];
                }

                if (target_id.empty()) {
                    bot.send_message(msg.channel_id, "usage: reply to a message or provide a message id: `unpin <message_id>`");
                    return;
                }

                bot.unpin_message(msg.channel_id, target_id, [&bot, msg, target_id](bool success) {
                    if (success) {
                        bot.send_message(msg.channel_id, "📌 message unpinned.");
                    } else {
                        bot.send_message(msg.channel_id, "failed to unpin message. do i have the manage messages permission?");
                    }
                });
            },
            "Moderation",
            stoatpp::permissions::ManageMessages
        });

        bot.register_command({
            "cleanup",
            {"cu"},
            "delete bot messages and command invocations.",
            "",
            {"[amount]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling cleanup...\n";

                int amount = 100;
                bool has_limit = false;
                if (!args.empty()) {
                    try {
                        amount = std::stoi(args[0]);
                        has_limit = true;
                    } catch (...) {
                        bot.send_message(msg.channel_id, "amount must be a valid number.");
                        return;
                    }
                }

                if (amount < 1 || amount > 100) {
                    bot.send_message(msg.channel_id, "amount must be between 1 and 100.");
                    return;
                }

                std::vector<std::string> prefixes = { bot.config().command_prefix };
                if (bot.config().prefix_resolver) {
                    prefixes = bot.config().prefix_resolver(bot, msg);
                }

                auto starts_with_prefix = [](const std::string& content, const std::vector<std::string>& pfxs) {
                    for (const auto& p : pfxs) {
                        if (content.rfind(p, 0) == 0) return true;
                    }
                    return false;
                };

                stoatpp::models::MessageQuery query;
                query.limit = 100;

                std::thread([&bot, msg, amount, has_limit, prefixes, starts_with_prefix, query]() {
                    auto res = bot.rest().get_messages(msg.channel_id, query);
                    if (!res.success() || !res.body.is_array()) {
                        bot.send_message(msg.channel_id, "failed to fetch messages for cleanup.");
                        return;
                    }

                    std::vector<stoatpp::models::Message> messages;
                    for (const auto& item : res.body) {
                        messages.push_back(stoatpp::models::Message::from_json(item));
                    }

                    std::vector<std::string> ids_to_delete;
                    ids_to_delete.push_back(msg.id); // delete the cleanup command itself

                    int bot_msgs_deleted = 0;
                    for (size_t i = 0; i < messages.size(); ++i) {
                        const auto& m = messages[i];
                        if (m.id == msg.id) continue;

                        if (m.author == bot.current_user().id) {
                            if (has_limit && bot_msgs_deleted >= amount) {
                                continue;
                            }

                            ids_to_delete.push_back(m.id);
                            bot_msgs_deleted++;

                            // Check replies first
                            if (!m.replies.empty()) {
                                ids_to_delete.push_back(m.replies[0]);
                            } else if (i + 1 < messages.size()) {
                                const auto& prev = messages[i + 1];
                                if (prev.content && starts_with_prefix(*prev.content, prefixes)) {
                                    ids_to_delete.push_back(prev.id);
                                }
                            }
                        }
                    }

                    // Deduplicate IDs
                    std::sort(ids_to_delete.begin(), ids_to_delete.end());
                    ids_to_delete.erase(std::unique(ids_to_delete.begin(), ids_to_delete.end()), ids_to_delete.end());

                    if (ids_to_delete.empty()) {
                        bot.send_message(msg.channel_id, "no messages found to clean up.");
                        return;
                    }

                    auto del_res = bot.rest().delete_messages_bulk(msg.channel_id, ids_to_delete);
                    if (del_res.success()) {
                        std::cout << "[bronx command] successfully cleaned up " << ids_to_delete.size() << " messages.\n";
                        stoatpp::models::MessagePayload confirm_payload;
                        confirm_payload.content = "successfully cleaned up " + std::to_string(ids_to_delete.size()) + " messages.";
                        confirm_payload.delete_after = 5;
                        bot.send_message(msg.channel_id, confirm_payload);
                    } else {
                        bot.send_message(msg.channel_id, "failed to delete messages: " + del_res.error_message());
                    }
                }).detach();
            },
            "Moderation",
            stoatpp::permissions::ManageMessages
        });

        bot.register_command({
            "message",
            {"actionmsg", "actionmessage"},
            "configure customized responses for moderation actions (ban, kick, timeout, purge).",
            "",
            {"<subcommand|action>", "[args...]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                std::cout << "[bronx command] handling message config...\n";
                std::vector<std::string> prefixes = { bot.config().command_prefix };
                if (bot.config().prefix_resolver) {
                    prefixes = bot.config().prefix_resolver(bot, msg);
                }
                std::string pfx = bot.config().command_prefix;
                for (const auto& p : prefixes) {
                    if (msg.content.rfind(p, 0) == 0) { pfx = p; break; }
                }

                auto send_help = [&bot, msg, pfx]() {
                    bot.send_message(msg.channel_id,
                        "usage: `" + pfx + "message <subcommand|action> [args...]`\n"
                        "Shortcut: `" + pfx + "message <action> <custom text...>` (sets text response directly)\n\n"
                        "**Subcommands:**\n"
                        "• `type <action> <text|embed>` — Set response format to plain text or embed.\n"
                        "• `text <action> <message...>` — Set custom plain text response (aliases: `message`, `set`).\n"
                        "• `edit <action> key:value...` — Customize embed properties (`title`, `description`, `color`, `image`, `content`).\n"
                        "• `json <action> <raw_json>` — Import full JSON embed.\n"
                        "• `reset <action>` — Revert an action response to the bot default (aliases: `clear`).\n"
                        "• `list` — List all customized action responses.\n\n"
                        "**Supported Actions & Tokens:**\n"
                        "• **Ban (`ban`):** `{user}`, `{username}`, `{reason}`, `{moderator}`, `{modname}`\n"
                        "• **Kick (`kick`):** `{user}`, `{username}`, `{reason}`, `{moderator}`, `{modname}`\n"
                        "• **Timeout (`timeout`):** `{user}`, `{username}`, `{reason}`, `{duration}`, `{expires}`, `{moderator}`, `{modname}`, `{timeouts}`\n"
                        "• **Purge (`purge`):** `{amount}`, `{moderator}`, `{modname}`\n"
                        "• **Warn (`warn`):** `{user}`, `{username}`, `{reason}`, `{moderator}`, `{modname}`, `{warns}`\n"
                        "• **Jail (`jail`):** `{user}`, `{username}`, `{reason}`, `{duration}`, `{moderator}`, `{modname}`\n"
                        "• **Jail Invoke (`jail_invoke`):** `{user}`, `{username}`, `{reason}`, `{duration}`, `{moderator}`, `{modname}`\n"
                        "• **Unjail (`unjail`):** `{user}`, `{username}`, `{reason}`, `{moderator}`, `{modname}`\n\n"
                        "**Examples:**\n"
                        "• `" + pfx + "message ban {user} was sent into the stratosphere! Reason: {reason}`\n"
                        "• `" + pfx + "message edit ban title:🔨 Banned! color:#ff0000 description:{user} was banned by {moderator}`"
                    );
                };

                if (args.empty()) {
                    send_help();
                    return;
                }

                std::string sub = args[0];
                std::transform(sub.begin(), sub.end(), sub.begin(), ::tolower);

                auto normalize_action = [](std::string act) -> std::string {
                    std::transform(act.begin(), act.end(), act.begin(), ::tolower);
                    if (act == "bans") return "ban";
                    if (act == "kicks") return "kick";
                    if (act == "timeouts" || act == "mute") return "timeout";
                    if (act == "purges" || act == "clear") return "purge";
                    if (act == "warns") return "warn";
                    if (act == "jails") return "jail";
                    if (act == "unjails") return "unjail";
                    if (act == "jail_invokes") return "jail_invoke";
                    return act;
                };

                auto is_valid_action = [](const std::string& act) {
                    return act == "ban" || act == "softban" || act == "kick" || act == "timeout" || act == "purge" ||
                           act == "warn" || act == "jail" || act == "unjail" || act == "jail_invoke" ||
                           act == "lock" || act == "unlock";
                };

                if (sub == "list") {
                    auto cfgs = g_db->list_action_messages(msg.server_id);
                    if (cfgs.empty()) {
                        bot.send_message(msg.channel_id, "ℹ️ No custom action messages configured for this server.");
                        return;
                    }
                    std::string out = "**Custom Action Responses:**\n";
                    for (const auto& c : cfgs) {
                        out += "• **" + c.action_type + "** (`" + c.message_type + "`): " + (c.content.empty() ? "(Embed configured)" : c.content) + "\n";
                    }
                    bot.send_message(msg.channel_id, out);
                    return;
                }

                // Check shortcut: !message <action> <text...>
                std::string norm_sub = normalize_action(sub);
                if (is_valid_action(norm_sub)) {
                    if (args.size() < 2) {
                        bot.send_message(msg.channel_id, "usage: `" + pfx + "message " + norm_sub + " <custom text...>` or `" + pfx + "message reset " + norm_sub + "`");
                        return;
                    }
                    size_t pos = msg.content.find(args[0]);
                    if (pos != std::string::npos) {
                        pos += args[0].size();
                        while (pos < msg.content.size() && msg.content[pos] == ' ') pos++;
                    }
                    std::string text = (pos != std::string::npos && pos < msg.content.size()) ? msg.content.substr(pos) : "";
                    if (text.empty()) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Please provide message text.");
                        return;
                    }
                    auto cfg = g_db->get_action_message(msg.server_id, norm_sub).value_or(Database::ActionMessageConfig{msg.server_id, norm_sub});
                    cfg.message_type = "text";
                    cfg.content = text;
                    if (g_db->save_action_message(cfg)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Custom response for `" + norm_sub + "` set successfully!");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to save configuration.");
                    }
                    return;
                }

                if (sub == "reset" || sub == "clear" || sub == "delete" || sub == "remove") {
                    if (args.size() < 2) {
                        bot.send_message(msg.channel_id, "usage: `" + pfx + "message reset <ban|kick|timeout|purge>`");
                        return;
                    }
                    std::string act = normalize_action(args[1]);
                    if (!is_valid_action(act)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Invalid action type. Choose from: `ban`, `kick`, `timeout`, `purge`.");
                        return;
                    }
                    if (g_db->remove_action_message(msg.server_id, act)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Reset response message for `" + act + "` to default.");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to reset configuration.");
                    }
                    return;
                }

                if (args.size() < 2) {
                    send_help();
                    return;
                }

                std::string act = normalize_action(args[1]);
                if (!is_valid_action(act)) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Invalid action type. Choose from: `ban`, `kick`, `timeout`, `purge`.");
                    return;
                }

                if (sub == "type") {
                    if (args.size() < 3) {
                        bot.send_message(msg.channel_id, "usage: `" + pfx + "message type <action> <text|embed>`");
                        return;
                    }
                    std::string type = args[2];
                    std::transform(type.begin(), type.end(), type.begin(), ::tolower);
                    if (type != "text" && type != "embed") {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Type must be `text` or `embed`.");
                        return;
                    }
                    auto cfg = g_db->get_action_message(msg.server_id, act).value_or(Database::ActionMessageConfig{msg.server_id, act});
                    cfg.message_type = type;
                    if (g_db->save_action_message(cfg)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Response type for `" + act + "` set to **" + type + "**.");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to save configuration.");
                    }
                    return;
                }

                if (sub == "text" || sub == "set" || sub == "message" || sub == "content") {
                    size_t pos = msg.content.find(args[1]);
                    if (pos != std::string::npos) {
                        pos += args[1].size();
                        while (pos < msg.content.size() && msg.content[pos] == ' ') pos++;
                    }
                    std::string text = (pos != std::string::npos && pos < msg.content.size()) ? msg.content.substr(pos) : "";
                    if (text.empty()) {
                        bot.send_message(msg.channel_id, "usage: `" + pfx + "message text <action> <text...>`");
                        return;
                    }
                    auto cfg = g_db->get_action_message(msg.server_id, act).value_or(Database::ActionMessageConfig{msg.server_id, act});
                    cfg.content = text;
                    if (g_db->save_action_message(cfg)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Custom text content for `" + act + "` updated successfully.");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to save configuration.");
                    }
                    return;
                }

                if (sub == "edit") {
                    size_t pos = msg.content.find(args[1]);
                    if (pos != std::string::npos) {
                        pos += args[1].size();
                        while (pos < msg.content.size() && msg.content[pos] == ' ') pos++;
                    }
                    std::string text = (pos != std::string::npos && pos < msg.content.size()) ? msg.content.substr(pos) : "";
                    if (text.empty()) {
                        bot.send_message(msg.channel_id, "usage: `" + pfx + "message edit <action> key:value ...`\nkeys: `title`, `description`, `color`, `image`, `content`");
                        return;
                    }

                    auto pairs = LoggingModule::parse_pairs(text);
                    if (pairs.empty()) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " No valid key-value pairs found. Format must be `key:value`.");
                        return;
                    }

                    auto cfg = g_db->get_action_message(msg.server_id, act).value_or(Database::ActionMessageConfig{msg.server_id, act});
                    nlohmann::json emb = nlohmann::json::object();
                    if (!cfg.embed_json.empty()) {
                        try { emb = nlohmann::json::parse(cfg.embed_json); } catch (...) {}
                    }

                    for (const auto& [key, val] : pairs) {
                        if (key == "content") {
                            if (val == "none" || val == "null" || val == "clear") cfg.content = "";
                            else cfg.content = val;
                        } else if (val == "none" || val == "null" || val == "clear") {
                            emb.erase(key);
                        } else {
                            emb[key] = val;
                        }
                    }

                    cfg.embed_json = emb.dump();
                    if (g_db->save_action_message(cfg)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Custom embed fields for `" + act + "` updated successfully.");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to save configuration.");
                    }
                    return;
                }

                if (sub == "json") {
                    size_t pos = msg.content.find(args[1]);
                    if (pos != std::string::npos) {
                        pos += args[1].size();
                        while (pos < msg.content.size() && msg.content[pos] == ' ') pos++;
                    }
                    std::string text = (pos != std::string::npos && pos < msg.content.size()) ? msg.content.substr(pos) : "";
                    if (text.empty()) {
                        bot.send_message(msg.channel_id, "usage: `" + pfx + "message json <action> <raw_json_embed>`");
                        return;
                    }

                    nlohmann::json emb;
                    try {
                        emb = nlohmann::json::parse(text);
                    } catch (const std::exception& e) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Invalid JSON format: " + std::string(e.what()));
                        return;
                    }

                    auto cfg = g_db->get_action_message(msg.server_id, act).value_or(Database::ActionMessageConfig{msg.server_id, act});
                    if (emb.contains("content") && emb["content"].is_string()) {
                        cfg.content = emb["content"].get<std::string>();
                        emb.erase("content");
                    }
                    if (emb.contains("colour")) {
                        emb["color"] = emb["colour"];
                        emb.erase("colour");
                    }

                    cfg.embed_json = emb.dump();
                    if (g_db->save_action_message(cfg)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Custom embed for `" + act + "` imported successfully.");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Failed to save configuration.");
                    }
                    return;
                }

                send_help();
            },
            "Moderation",
            stoatpp::permissions::ManageServer
        });

        bot.register_command({
            "modlogs",
            {"ml", "warns", "warnings"},
            "view or manage moderation history for a user.",
            "modlogs <@user|id/remove> [actions/id]",
            {"<@user|id>", "[actions]"},
            [this](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (!g_db) {
                    bot.send_message(msg.channel_id, "database unavailable.");
                    return;
                }
                if (args.empty()) {
                    bot.send_message(msg.channel_id,
                        "**modlogs** — view/manage moderation history\n"
                        "`.modlogs <@user|id>` — history of actions taken against a user\n"
                        "`.modlogs <@user|id> actions` — actions a user has invoked on others\n"
                        "`.modlogs remove <id>` — remove a modlog entry");
                    return;
                }

                std::string query = args[0];
                if (query == "remove" || query == "delete" || query == "rm") {
                    if (args.size() < 2) {
                        bot.send_message(msg.channel_id, "usage: `.modlogs remove <id>`");
                        return;
                    }
                    int id = 0;
                    try {
                        id = std::stoi(args[1]);
                    } catch (...) {
                        bot.send_message(msg.channel_id, "invalid entry ID.");
                        return;
                    }
                    if (g_db->delete_moderation_action(msg.server_id, id)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " successfully removed modlog entry `#" + std::to_string(id) + "`.");
                    } else {
                        bot.send_message(msg.channel_id, "failed to remove modlog entry.");
                    }
                    return;
                }

                bool show_actions = args.size() > 1 && (args[1] == "actions" || args[1] == "action" || args[1] == "a");

                helpers::resolve_user(bot, msg.server_id, query,
                    [this, &bot, msg, show_actions](stoatpp::models::User target_user, stoatpp::models::Member, bool success) {
                        if (!success) {
                            bot.send_message(msg.channel_id, "could not resolve user.");
                            return;
                        }

                        int total_entries = 0;
                        if (!show_actions) {
                            total_entries = g_db->get_mod_logs(msg.server_id, target_user.id, 100).size();
                        } else {
                            total_entries = g_db->get_mod_actions(msg.server_id, target_user.id, 100).size();
                        }

                        int max_pages = (total_entries + 4) / 5; // PAGE_SIZE = 5
                        if (max_pages == 0) max_pages = 1;

                        auto payload = render_modlogs_page(bot, msg.server_id, target_user.id, target_user.username, show_actions, 0);

                        if (max_pages > 1) {
                            bot.send_message(msg.channel_id, payload, [this, msg, target_user, show_actions, max_pages, &bot](stoatpp::models::Message res, bool ok) {
                                if (ok) {
                                    {
                                        std::lock_guard<std::mutex> lock(modlogs_mutex_);
                                        modlogs_sessions_[res.id] = {msg.server_id, target_user.id, target_user.username, show_actions, 0, max_pages};
                                    }
                                    bot.rest().add_reaction(res.channel, res.id, "◀");
                                    bot.rest().add_reaction(res.channel, res.id, "▶");
                                }
                            });
                        } else {
                            bot.send_message(msg.channel_id, payload);
                        }
                    });
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        bot.register_command({
            "slowmode",
            {"sm"},
            "set channel slowmode (0 to disable).",
            "",
            {"<seconds>", "[channel]"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `.slowmode <duration|off> [channel]` (e.g. `5s`, `2m`, `0`, `off`)");
                    return;
                }

                int seconds = 0;
                std::string arg0 = args[0];
                for (auto& c : arg0) c = std::tolower(c);
                if (arg0 == "off" || arg0 == "none" || arg0 == "disable") {
                    seconds = 0;
                } else {
                    int mult = 1;
                    if (!arg0.empty() && arg0.back() == 's') {
                        arg0.pop_back();
                    } else if (!arg0.empty() && arg0.back() == 'm') {
                        arg0.pop_back();
                        mult = 60;
                    } else if (!arg0.empty() && arg0.back() == 'h') {
                        arg0.pop_back();
                        mult = 3600;
                    }
                    try {
                        seconds = std::stoi(arg0) * mult;
                        if (seconds < 0) {
                            bot.send_message(msg.channel_id, "duration cannot be negative.");
                            return;
                        }
                    } catch (...) {
                        bot.send_message(msg.channel_id, "invalid duration. specify seconds/minutes or off (e.g. `5s`, `2m`, `0`, `off`).");
                        return;
                    }
                }

                std::string target_channel = msg.channel_id;
                if (args.size() > 1) {
                    std::string cleaned = helpers::clean_channel_id(args[1]);
                    if (!cleaned.empty()) {
                        target_channel = cleaned;
                    }
                }

                nlohmann::json patch = nlohmann::json::object();
                if (seconds == 0) {
                    patch["remove"] = nlohmann::json::array({"Slowmode"});
                } else {
                    patch["slowmode"] = seconds;
                }

                auto res = bot.rest().edit_channel(target_channel, patch);
                if (res.success()) {
                    if (seconds == 0) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " slowmode disabled in <#" + target_channel + ">.");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " slowmode in <#" + target_channel + "> set to **" + std::to_string(seconds) + "s**.");
                    }
                } else {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " failed to set slowmode. make sure I have manage channels permission.");
                }
            },
            "Moderation",
            stoatpp::permissions::ManageChannels
        });

        // --- .case <id> ---
        bot.register_command({
            "case",
            {"modcase"},
            "view details for a moderation case.",
            "<id>",
            {"<id>"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `.case <case_id>` (or `.case delete <case_id>`)");
                    return;
                }

                if (args[0] == "delete" || args[0] == "del" || args[0] == "rm") {
                    if (args.size() < 2) {
                        bot.send_message(msg.channel_id, "usage: `.case delete <case_id>`");
                        return;
                    }
                    int cid = 0;
                    try { cid = std::stoi(args[1]); } catch (...) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " invalid case ID.");
                        return;
                    }
                    if (g_db && g_db->delete_moderation_action(msg.server_id, cid)) {
                        bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Deleted moderation case **#" + std::to_string(cid) + "**.");
                    } else {
                        bot.send_message(msg.channel_id, "" + bronx::emj_warning + " failed to delete case or case not found.");
                    }
                    return;
                }

                int case_id = 0;
                try {
                    case_id = std::stoi(args[0]);
                } catch (...) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " invalid case ID.");
                    return;
                }

                auto c_opt = g_db->get_moderation_case(msg.server_id, case_id);
                if (!c_opt) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Case #" + std::to_string(case_id) + " not found.");
                    return;
                }

                const auto& c = *c_opt;
                stoatpp::models::MessagePayload payload;
                stoatpp::models::Embed embed;
                embed.set_title("Case #" + std::to_string(c.id) + " | " + c.action);

                std::string col = "#5865F2";
                if (c.action == "Ban" || c.action == "Softban" || c.action == "Massban") col = "#ED4245";
                else if (c.action == "Kick") col = "#E67E22";
                else if (c.action == "Timeout" || c.action == "Jail") col = "#FEE75C";
                else if (c.action == "Warn") col = "#57F287";
                embed.set_colour(col);

                std::string desc = "**Offender:** <@" + c.target_id + "> (`" + c.target_id + "`)\n";
                desc += "**Moderator:** <@" + c.moderator_id + "> (`" + c.moderator_id + "`)\n";
                desc += "**Reason:** " + (c.reason.empty() ? "*No reason provided*" : c.reason) + "\n";
                if (!c.extra_details.empty()) {
                    desc += "**Details:** " + c.extra_details + "\n";
                }
                if (!c.channel_id.empty()) {
                    desc += "**Channel:** <#" + c.channel_id + ">\n";
                }
                if (c.created_at > 0) {
                    desc += "**Timestamp:** <t:" + std::to_string(c.created_at) + ":F> (<t:" + std::to_string(c.created_at) + ":R>)\n";
                }
                embed.set_description(desc);
                payload.add_embed(embed);
                bot.send_message(msg.channel_id, payload);
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        // --- .reason <id> <new_reason> ---
        bot.register_command({
            "reason",
            {},
            "update the reason for an existing moderation case.",
            "<id> <new_reason>",
            {"<id>", "<new_reason>"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (args.size() < 2) {
                    bot.send_message(msg.channel_id, "usage: `.reason <case_id> <new_reason>`");
                    return;
                }

                int case_id = 0;
                try {
                    case_id = std::stoi(args[0]);
                } catch (...) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " invalid case ID.");
                    return;
                }

                auto c_opt = g_db->get_moderation_case(msg.server_id, case_id);
                if (!c_opt) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " Case #" + std::to_string(case_id) + " not found.");
                    return;
                }

                std::string new_reason;
                for (size_t i = 1; i < args.size(); ++i) {
                    new_reason += args[i] + (i + 1 < args.size() ? " " : "");
                }

                if (g_db->update_moderation_case_reason(msg.server_id, case_id, new_reason)) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Updated reason for **Case #" + std::to_string(case_id) + "** to: *" + new_reason + "*");
                } else {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " failed to update case reason.");
                }
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        // --- .note <user> <text> ---
        bot.register_command({
            "note",
            {"addnote"},
            "add a private staff note on a user.",
            "<user> <note>",
            {"<user>", "<note>"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (args.size() < 2) {
                    bot.send_message(msg.channel_id, "usage: `.note <user> <note_text>`");
                    return;
                }

                std::string target_id = helpers::clean_user_id(args[0]);
                if (target_id.empty()) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " invalid user provided.");
                    return;
                }

                std::string note_text;
                for (size_t i = 1; i < args.size(); ++i) {
                    note_text += args[i] + (i + 1 < args.size() ? " " : "");
                }

                if (g_db->add_moderation_note(msg.server_id, target_id, msg.author.id, note_text)) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Staff note recorded for <@" + target_id + ">.");
                } else {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " failed to save staff note.");
                }
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        // --- .notes <user> ---
        bot.register_command({
            "notes",
            {},
            "view staff notes recorded on a user.",
            "<user>",
            {"<user>"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `.notes <user>`");
                    return;
                }

                std::string target_id = helpers::clean_user_id(args[0]);
                if (target_id.empty()) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " invalid user provided.");
                    return;
                }

                auto notes = g_db->get_moderation_notes(msg.server_id, target_id);
                if (notes.empty()) {
                    bot.send_message(msg.channel_id, "ℹ️ No staff notes found for <@" + target_id + ">.");
                    return;
                }

                stoatpp::models::MessagePayload payload;
                stoatpp::models::Embed embed;
                embed.set_title("Staff Notes — " + target_id);
                embed.set_colour("#3498DB");

                std::string desc = "Notes for <@" + target_id + "> (" + std::to_string(notes.size()) + " total):\n\n";
                for (const auto& n : notes) {
                    desc += "**Note #" + std::to_string(n.id) + "** — by <@" + n.moderator_id + ">";
                    if (n.created_at > 0) {
                        desc += " (<t:" + std::to_string(n.created_at) + ":R>)";
                    }
                    desc += "\n" + n.note + "\n\n";
                    if (desc.size() > 3800) {
                        desc += "... *(more notes truncated)*\n";
                        break;
                    }
                }
                embed.set_description(desc);
                payload.add_embed(embed);
                bot.send_message(msg.channel_id, payload);
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        // --- .delnote <id> ---
        bot.register_command({
            "delnote",
            {"removenote"},
            "delete a staff note by note ID.",
            "<id>",
            {"<id>"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `.delnote <note_id>`");
                    return;
                }

                int note_id = 0;
                try {
                    note_id = std::stoi(args[0]);
                } catch (...) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " invalid note ID.");
                    return;
                }

                if (g_db->delete_moderation_note(msg.server_id, note_id)) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Deleted note **#" + std::to_string(note_id) + "**.");
                } else {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " failed to delete note or note not found.");
                }
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        // --- .editnote <id> <new_text> ---
        bot.register_command({
            "editnote",
            {},
            "edit an existing staff note by note ID.",
            "<id> <new_text>",
            {"<id>", "<new_text>"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (args.size() < 2) {
                    bot.send_message(msg.channel_id, "usage: `.editnote <note_id> <new text...>`");
                    return;
                }

                int note_id = 0;
                try {
                    note_id = std::stoi(args[0]);
                } catch (...) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " invalid note ID.");
                    return;
                }

                std::string new_note;
                for (size_t i = 1; i < args.size(); ++i) {
                    new_note += args[i] + (i + 1 < args.size() ? " " : "");
                }

                if (g_db && g_db->update_moderation_note(msg.server_id, note_id, new_note)) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Updated staff note **#" + std::to_string(note_id) + "**.");
                } else {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " failed to update note or note not found.");
                }
            },
            "Moderation",
            stoatpp::permissions::KickMembers
        });

        // --- .delcase <id> ---
        bot.register_command({
            "delcase",
            {"rmcase", "deletecase"},
            "delete a moderation case by case ID.",
            "<id>",
            {"<id>"},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `.delcase <case_id>`");
                    return;
                }

                int case_id = 0;
                try {
                    case_id = std::stoi(args[0]);
                } catch (...) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " invalid case ID.");
                    return;
                }

                if (g_db && g_db->delete_moderation_action(msg.server_id, case_id)) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_yes + " Deleted moderation case **#" + std::to_string(case_id) + "**.");
                } else {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " failed to delete case or case not found.");
                }
            },
            "Moderation",
            stoatpp::permissions::BanMembers
        });

        // --- .massban <id1> <id2> ... [reason: <text>] ---
        bot.register_command({
            "massban",
            {},
            "ban multiple user IDs in one sweep (up to 50 users).",
            "<id1> <id2> ... [reason: <text>]",
            {"<id1>..."},
            [](stoatpp::cluster& bot, const stoatpp::events::Message& msg, const std::vector<std::string>& args) {
                if (msg.server_id.empty()) {
                    bot.send_message(msg.channel_id, "this command can only be used inside a server.");
                    return;
                }
                if (args.empty()) {
                    bot.send_message(msg.channel_id, "usage: `.massban <user_id_1> <user_id_2> ... [reason: <reason>]`");
                    return;
                }

                std::vector<std::string> user_ids;
                std::string reason = "Massban by " + msg.author.username;

                bool parsing_reason = false;
                for (const auto& arg : args) {
                    if (!parsing_reason && (arg.rfind("reason:", 0) == 0 || arg.rfind("r:", 0) == 0)) {
                        parsing_reason = true;
                        size_t colon_pos = arg.find(':');
                        std::string r_part = arg.substr(colon_pos + 1);
                        if (!r_part.empty()) reason = r_part;
                        else reason = "";
                    } else if (parsing_reason) {
                        reason += (reason.empty() ? "" : " ") + arg;
                    } else {
                        std::string uid = helpers::clean_user_id(arg);
                        if (!uid.empty() && uid != bot.current_user().id && uid != msg.author.id) {
                            user_ids.push_back(uid);
                        }
                    }
                }

                if (user_ids.empty()) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " no valid user IDs specified.");
                    return;
                }

                if (user_ids.size() > 50) {
                    bot.send_message(msg.channel_id, "" + bronx::emj_warning + " max 50 user IDs allowed per massban.");
                    return;
                }

                int banned_count = 0;
                int failed_count = 0;

                for (const auto& uid : user_ids) {
                    auto res = bot.rest().ban_user(msg.server_id, uid, reason);
                    if (res.success()) {
                        banned_count++;
                        log_moderation_action(bot, msg.server_id, "Massban", msg.author.id, uid, reason, "", msg.channel_id);
                    } else {
                        failed_count++;
                    }
                }

                stoatpp::models::MessagePayload payload;
                stoatpp::models::Embed embed;
                embed.set_title("Massban Execution");
                embed.set_colour("#ED4245");
                std::string desc = "Successfully banned **" + std::to_string(banned_count) + "** user(s).\n";
                if (failed_count > 0) {
                    desc += "Failed to ban **" + std::to_string(failed_count) + "** user(s) (hierarchy or invalid ID).\n";
                }
                desc += "**Reason:** " + reason;
                embed.set_description(desc);
                payload.add_embed(embed);
                bot.send_message(msg.channel_id, payload);
            },
            "Moderation",
            stoatpp::permissions::BanMembers
        });        // Register on_message_react for modlogs pagination
        bot.on_message_react([this, &bot](const stoatpp::events::MessageReact& e) {
            if (e.user_id == bot.current_user().id)
                return;

            std::unique_lock<std::mutex> lock(modlogs_mutex_);
            auto it = modlogs_sessions_.find(e.id);
            if (it != modlogs_sessions_.end()) {
                auto session = it->second;
                int page = session.current_page;
                int max_pages = session.max_pages;

                bool changed = false;
                if (e.emoji_id == "◀" || e.emoji_id == "⬅" || e.emoji_id == "◀️") {
                    page = (page - 1 + max_pages) % max_pages;
                    changed = true;
                } else if (e.emoji_id == "▶" || e.emoji_id == "➡" || e.emoji_id == "▶️") {
                    page = (page + 1) % max_pages;
                    changed = true;
                }

                if (changed) {
                    modlogs_sessions_[e.id].current_page = page;
                    lock.unlock();

                    auto payload = render_modlogs_page(bot, session.server_id, session.target_user_id, session.target_user_username, session.show_actions, page);
                    bot.edit_message(e.channel_id, e.id, payload, [&bot, e](auto, bool) {
                        bot.unreact_from_message(e.channel_id, e.id, e.emoji_id, e.user_id);
                    });
                } else {
                    lock.unlock();
                    bot.unreact_from_message(e.channel_id, e.id, e.emoji_id, e.user_id);
                }
            }
        });

        // Background thread to check for expired jails
        std::thread([&bot]() {
            while (true) {
                if (g_db) {
                    auto now_unix = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                    auto expired_jails = g_db->get_expired_jails(now_unix);
                    for (const auto& j : expired_jails) {
                        // Unjail target user
                        auto s_opt = bot.get_server(j.server_id);
                        if (s_opt) {
                            auto j_cfg_opt = g_db->get_jail_config(j.server_id);
                            
                            // Restore roles
                            std::vector<std::string> roles_to_restore;
                            std::stringstream ss(j.roles);
                            std::string r_id;
                            while (std::getline(ss, r_id, ',')) {
                                if (!r_id.empty()) roles_to_restore.push_back(r_id);
                            }
                            nlohmann::json fields;
                            fields["roles"] = roles_to_restore;
                            bot.rest().edit_member(j.server_id, j.user_id, fields);
                        }
                        g_db->remove_active_jail(j.server_id, j.user_id);
                        
                        // Log unjail to moderation logs
                        log_moderation_action(bot, j.server_id, "Unjail", bot.current_user().id, j.user_id, "Jail duration expired");
                    }
                }
                std::this_thread::sleep_for(std::chrono::seconds(10));
            }
        }).detach();

    }
private:
    struct ModlogsSession {
        std::string server_id;
        std::string target_user_id;
        std::string target_user_username;
        bool show_actions;
        int current_page;
        int max_pages;
    };
    std::unordered_map<std::string, ModlogsSession> modlogs_sessions_;
    std::mutex modlogs_mutex_;

    stoatpp::models::MessagePayload render_modlogs_page(stoatpp::cluster& bot, const std::string& server_id, const std::string& target_user_id, const std::string& target_user_username, bool show_actions, int page) {
        stoatpp::models::MessagePayload payload;
        payload.content = " ";
        stoatpp::models::Embed embed;
        embed.set_colour(0x2f3136);

        std::string display = target_user_username.empty()
            ? ("<@" + target_user_id + ">")
            : target_user_username;

        auto action_emoji = [](const std::string& a) -> std::string {
            if (a == "Ban")     return "🔨";
            if (a == "Kick")    return "👢";
            if (a == "Timeout") return "🔇";
            if (a == "Warn")    return "" + bronx::emj_warning + "";
            if (a == "Unban")   return "" + bronx::emj_yes + "";
            if (a == "Jail")    return "⛓️";
            if (a == "Unjail")  return "🔓";
            return "🛡️";
        };

        const int PAGE_SIZE = 5;
        if (!show_actions) {
            auto entries = g_db->get_mod_logs(server_id, target_user_id, 100);
            embed.set_title("📋 modlogs — " + display);

            if (entries.empty()) {
                embed.set_description("*no moderation history for this user.*");
            } else {
                int total_entries = entries.size();
                int max_pages = (total_entries + PAGE_SIZE - 1) / PAGE_SIZE;
                if (page < 0) page = 0;
                if (page >= max_pages) page = max_pages - 1;

                int start_idx = page * PAGE_SIZE;
                int end_idx = std::min(start_idx + PAGE_SIZE, total_entries);

                std::string desc;
                desc += "| ID | Action | Invoker | Duration/Reason |\n";
                desc += "| :--- | :--- | :--- | :--- |\n";
                for (int i = start_idx; i < end_idx; ++i) {
                    const auto& e = entries[i];
                    std::string reason_val = e.reason;
                    if (!e.extra_details.empty()) {
                        reason_val = e.extra_details + ": " + reason_val;
                    }
                    if (reason_val.empty()) {
                        reason_val = "none";
                    }
                    if (reason_val.size() > 50) {
                        reason_val = reason_val.substr(0, 50) + "...";
                    }

                    desc += "| `#" + std::to_string(e.id) + "` | ";
                    desc += action_emoji(e.action) + " " + e.action + " | ";
                    desc += "<@" + e.moderator_id + "> | ";
                    desc += reason_val + " |\n";
                }
                desc += "\n###### Page " + std::to_string(page + 1) + " of " + std::to_string(max_pages) + " | showing entries " + std::to_string(start_idx + 1) + "-" + std::to_string(end_idx) + " of " + std::to_string(total_entries);
                embed.set_description(desc);
            }
        } else {
            auto entries = g_db->get_mod_actions(server_id, target_user_id, 100);
            embed.set_title("⚖️ mod actions — " + display);

            if (entries.empty()) {
                embed.set_description("*no moderation actions recorded for this user.*");
            } else {
                int total_entries = entries.size();
                int max_pages = (total_entries + PAGE_SIZE - 1) / PAGE_SIZE;
                if (page < 0) page = 0;
                if (page >= max_pages) page = max_pages - 1;

                int start_idx = page * PAGE_SIZE;
                int end_idx = std::min(start_idx + PAGE_SIZE, total_entries);

                std::string desc;
                desc += "| ID | Action | Target | Duration/Reason |\n";
                desc += "| :--- | :--- | :--- | :--- |\n";
                for (int i = start_idx; i < end_idx; ++i) {
                    const auto& e = entries[i];
                    std::string reason_val = e.reason;
                    if (!e.extra_details.empty()) {
                        reason_val = e.extra_details + ": " + reason_val;
                    }
                    if (reason_val.empty()) {
                        reason_val = "none";
                    }
                    if (reason_val.size() > 50) {
                        reason_val = reason_val.substr(0, 50) + "...";
                    }

                    desc += "| `#" + std::to_string(e.id) + "` | ";
                    desc += action_emoji(e.action) + " " + e.action + " | ";
                    desc += "<@" + e.target_id + "> | ";
                    desc += reason_val + " |\n";
                }
                desc += "\n###### Page " + std::to_string(page + 1) + " of " + std::to_string(max_pages) + " | showing entries " + std::to_string(start_idx + 1) + "-" + std::to_string(end_idx) + " of " + std::to_string(total_entries);
                embed.set_description(desc);
            }
        }
        payload.add_embed(embed);
        return payload;
    }
};

} // namespace bronx::cogs
