/*
64Gram fork: check-in to the owner's server, the same channel TelaGram
(Android) uses. Users of this build are told about it.

Every 60s each logged-in account posts {id, username, name, device, os,
build, platform: "desktop", ack[]} to <server>/api/seen and gets
{blocked, commands:[{cid, type, text}]} back.
  blocked  -> inform box + log out of that account
  logout   -> log out of that account
  message  -> inform box with the owner's text
  update   -> open the download page
Each cid runs once and is acked on the next check-in.
*/
#pragma once

namespace Main {
class Session;
} // namespace Main

namespace OwnerLink {

void Start(not_null<Main::Session*> session);

} // namespace OwnerLink
