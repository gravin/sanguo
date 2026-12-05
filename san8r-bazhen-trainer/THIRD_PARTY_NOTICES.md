# Third-party notices

## Dear ImGui

This project fetches Dear ImGui `v1.91.9b` at configure time. Dear ImGui is Copyright (c) 2014-2025 Omar Cornut and contributors, and is distributed under the MIT License.

Source: <https://github.com/ocornut/imgui>

## SAN8RPK Cheat Table research reference

The public SAN8RPK Cheat Engine table by `bbfox@opencheattables.com` was consulted to cross-check the v1.1.0 manager pointer path and the officer loyalty field. The table is not bundled with or executed by this project. The relationship implementation and its runtime validation were independently derived against the running game process.

Discussion/source: <https://opencheattables.com/viewtopic.php?t=1784>

## Game-mechanics research references

The allocation rules for the optional city-management helper were derived from Koei Tecmo's official web manual: powerful officers and transported resources should be concentrated at frontlines, high-loyalty officers are recommended as governors, high-INT officers as tacticians, a governor's LEA/CHA affects natural troop growth, and stationed troops consume supplies. The public five-ability leader score also follows the manual's documented command effects (POL for cultivation/commerce, INT for science, LEA for repairs and combat, and STR for public order). Relationship grouping uses the manual's documented linking/assistance effects for synergetic officers, spouses, and sworn siblings.

- Parliament commands: <https://www.koeitecmoamerica.com/manual/rtk8-remake/en/5100.html>
- Annual overview and city resources: <https://www.koeitecmoamerica.com/manual/rtk8-remake/en/3200.html>
- Relationship chart and trust: <https://www.koeitecmoeurope.com/manual/rtk8-remake/en/3500.html>
- Statuses and ranks: <https://www.koeitecmoeurope.com/manual/rtk8-remake/en/3100.html>
- Officer abilities and traits: <https://www.koeitecmoeurope.com/manual/rtk8-remake/en/3300.html>

The rear-city priority for the Wang Zuo trait is based on the published producer interview explaining that Xun Yu's Wang Zuo increases natural soldier growth while he is a ruler or governor, cross-checked against the documented in-game trait list that also covers its governor/tactician activation.

- Producer interview: <https://www.gcores.com/articles/184886>
- Published trait-effect list: <https://www.ptt.cc/bbs/Koei/M.1726308325.A.DA8.html>

## Game trademarks

三国志8 REMAKE and related names are trademarks of their respective owners. This is an unofficial interoperability tool and is not affiliated with Koei Tecmo.
