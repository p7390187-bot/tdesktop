/*
64Gram fork: keep messages deleted by others, like AyuGram does.
*/
#pragma once

class History;
class HistoryItem;

namespace DeletedMessages {

// Enhanced setting "save_deleted", on unless switched off.
[[nodiscard]] bool Enabled();
void SetEnabled(bool enabled);

// Raw server copy of each created / edited message is kept in memory
// (bounded), so a deleted message can be written to disk with its media.
void Remember(
	not_null<History*> history,
	MsgId id,
	const MTPMessage &message);

// Called instead of destroying an item deleted on the server side.
// Returns true if the item stays in the chat marked as deleted.
[[nodiscard]] bool Keep(not_null<HistoryItem*> item);

[[nodiscard]] bool IsDeleted(not_null<const HistoryItem*> item);

// Puts messages deleted earlier back into a slice loaded from the server
// (newest first). includeNewer: the slice is the bottom of the history.
void Merge(
	not_null<History*> history,
	QVector<MTPMessage> &slice,
	bool includeNewer);

} // namespace DeletedMessages
