# Every feature module, in dependency order: each after the modules it
# requires (docs/modules/Module_Plan_Final.md §3), which is also the order the
# bot builds them in. Each is on unless its switch is off; one whose
# requirement is off stops the configure, naming both (cmake/modules.cmake).

# Voice has no switch: it is built when a module that requires it is.
option(LATIBOT_WITH_DECTALK "Build the dectalk module: /speak, /tts, /chat and custom voices" ON)
option(LATIBOT_WITH_MUSIC "Build the music module: /music" ON)
if(LATIBOT_WITH_DECTALK OR LATIBOT_WITH_MUSIC)
    add_subdirectory(voice)
endif()
if(LATIBOT_WITH_DECTALK)
    add_subdirectory(dectalk)
endif()
if(LATIBOT_WITH_MUSIC)
    add_subdirectory(music)
endif()

option(LATIBOT_WITH_LLM "Build the language model module: /llm, /memory and its answers" ON)
if(LATIBOT_WITH_LLM)
    add_subdirectory(llm)
endif()

option(LATIBOT_WITH_TRIGGERS "Build the triggers module: /trigger and its replies" ON)
if(LATIBOT_WITH_TRIGGERS)
    add_subdirectory(triggers)
endif()

option(LATIBOT_WITH_NICKNAMES "Build the nicknames module: /nickname, /nicknames and the history" ON)
if(LATIBOT_WITH_NICKNAMES)
    add_subdirectory(nicknames)
endif()

option(LATIBOT_WITH_MIDNIGHT "Build the midnight module: /midnight and the daily message" ON)
if(LATIBOT_WITH_MIDNIGHT)
    add_subdirectory(midnight)
endif()

option(LATIBOT_WITH_LINKS "Build the links module: /links, /urltoggle and link replacement" ON)
if(LATIBOT_WITH_LINKS)
    add_subdirectory(links)
endif()

option(LATIBOT_WITH_LINKSTATS "Build the linkstats module: /linkstats and reaction counts; requires links" ON)
if(LATIBOT_WITH_LINKSTATS)
    add_subdirectory(linkstats)
endif()

option(LATIBOT_WITH_SOUNDBOARD "Build the soundboard module: /soundboard, sounds as voice messages" ON)
if(LATIBOT_WITH_SOUNDBOARD)
    add_subdirectory(soundboard)
endif()

option(LATIBOT_WITH_EMOTES "Build the emotes module: Steal this emote" ON)
if(LATIBOT_WITH_EMOTES)
    add_subdirectory(emotes)
endif()

option(LATIBOT_WITH_IDEAS "Build the ideas module: /idea and /ideas, a suggestion box for the bot" ON)
if(LATIBOT_WITH_IDEAS)
    add_subdirectory(ideas)
endif()

option(LATIBOT_WITH_MINECRAFT "Build the minecraft module: /mc and /mcadmin, and a Minecraft server's feed" ON)
if(LATIBOT_WITH_MINECRAFT)
    add_subdirectory(minecraft)
endif()

option(LATIBOT_WITH_IMAGEGEN "Build the imagegen module: /imagine, /gallery and /imagegen, through the owner's ComfyUI" ON)
if(LATIBOT_WITH_IMAGEGEN)
    add_subdirectory(imagegen)
endif()
