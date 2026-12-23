# Changelog

All notable changes to this project will be documented in this file.

## How To Update

0. Exit from the game and check if GW2 HelperBox++ is still active in Task Manager, if so -> stop it
1. Download the new DLL and place it in addon dir: XXX\GW2\addons\GW2HB
2. Delete all .exe files in addon dir: XXX\GW2\addons\GW2HB
3. Start the game and load the Addon. This will trigger the download of the updated. exe files
4. Restart the game

## 1.4.0

- Added a list of the minis missing from your account to the Collections tab. Tradeable minis are grouped by the mini collections of the game with the buy order and instant-buy prices of each collection and mini, account bound minis are listed separately.
- Added a "Merge" button to the Squad Notes tab to load the notes from another player's file. They are shown separately under that player's name with how often they saw each account, and do not change your own notes. If several people have a note on the same player, each of them has their own row. The file dialog starts in the Downloads folder.
- Added a "Show My File" button to the Squad Notes tab that creates a file with your notes and shows it in its folder, so you can share it. It carries your account name or a nickname of your choice.
- Added an "Add Blocked Players" button to the Squad Notes tab that adds the players on your block list in the game to your notes. Like the Memory Reader tab, it is only part of debug builds.
- Added a popup in the top left corner when someone with a note joins your squad or party or is invited to it. Several popups are shown one after another for 3 seconds each.
- Added an optional squad notes sync with friends through a shared cloud folder. Notes and how often each person saw an account are shown separately per friend. The notes of your friends stay available after turning the sync off.
- Added a "Refresh All Accounts" button to the Completions and Characters tabs.
- Added a list of the characters with infinite gathering tools to the Characters tab.
- Added a price difference column to the outdated buy and sell orders.
- Added a list of your skill casts with the skill ID and whether the cast was successful to the Memory Reader tab, which is only part of debug builds. A cast that is stopped after the skill has already taken effect counts as successful, with quickness and slow taken into account.
- Added `scripts/compare_casts.py`, which compares the copied list of skill casts with an arcdps log.
- Added options to hide the dungeons and world bosses in the Completions tab. Like the option to show only the bosses of raids, they are in the Settings tab.
- Merged the Watchlist into the Prices tab and the Delivery Box into the Orders tab.
- The table in the Squad Notes tab now uses the whole height of the window, and all saved accounts are listed without ticking a checkbox first.
- The controls of the Collections tab and the column names of its tables now stay visible while scrolling.
- Split the Collections tab into a "Weapons" section at the top and a "Minis" section below it.
- Fixed cut off column names and an empty column at the end of the table in the Characters tab, and the sections below disappearing when that table was scrolled out of view. It also stays sorted after a refresh now.
- Fixed the mouse wheel scrolling a different list than the one under the mouse.
- Fixed squad notes counting players again after every map change.
- Fixed popups for outdated orders and price alerts appearing more than once. A price alert is armed again when its threshold is changed.
- Fixed squad_notes.json being overwritten with an empty list if it could not be read.

## 1.3.0

- Added a price-difference column to the collections tables showing the spread between buy order and instant buy values.
- Improved the collection pricing view with clearer buy-order and instant-buy totals for each set.

## 1.2.0

- Added Wizard Vault
- Added Weekly Stike Clears
- Added Daily Raids

## 1.1.0

- Merged Orders & Material Orders Tab
- Added Squad Notes Feature

## 1.0.0

- Restarted project as GW2HelperBox++
