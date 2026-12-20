#include "kernel/tidelock.hpp"

#include "core/json.hpp"
#include "fs/vfs.hpp"

#include <string_view>

namespace {
using std::string;
using std::string_view;

constexpr auto save_path = "/home/user/.tidelock.json";
constexpr auto help = R"(Usage: tidelock [ACTION [OBJECT]]
Calibrate the sea gauge. Find the missing float and line up the tide.
  tidelock look               Show the station and open routes
  tidelock west               Move north, south, east or west (n, s, e, w)
  tidelock inspect OBJECT     Read a mark or examine a mechanism
  tidelock take ITEM          Pick up an item
  tidelock drop ITEM          Leave an item here
  tidelock inventory          Check your pockets
  tidelock use OBJECT         Operate a control or fit a part
  tidelock hint               Suggest the next move
  tidelock restart            Reset the puzzle
Moves save automatically in /home/user/.tidelock.json.
)";

enum Place { Deck, Well, Barge, House, Pocket, Fitted };
constexpr const char* rooms[] = {"Valve deck", "Sounding well", "Float barge", "Gauge house"};
constexpr const char* directions[] = {"", "west", "east", "north"};
constexpr const char* returns[] = {"", "east", "west", "south"};

struct Game {
  int room = Deck, tide = 3;
  int crank = Well, buoy = Barge;
  bool won = false;

  bool open(int place) const {
    if (place == Well) return tide <= 1;
    if (place == Barge) return tide >= 6;
    return true;
  }

  json save() const {
    return {{"game","Tidelock"}, {"room",room}, {"tide",tide},
            {"crank",crank}, {"float",buoy}, {"won",won}};
  }

  bool load(const Node& node) {
    if (node.kind != NodeKind::File || node.content.size() > 256) return false;
    auto j = json::parse(node.content, nullptr, false);
    if (!j.is_object() || !j["won"].is_boolean()) return false;
    auto number = [&](const char* key, int& value, int limit) {
      const auto& n = j[key];
      if (!n.is_number_unsigned() || n.get<uint64_t>() > static_cast<uint64_t>(limit)) return false;
      value = n.get<int>();
      return true;
    };
    won = j["won"];
    return number("room", room, House) && number("tide", tide, 7) &&
           number("crank", crank, Fitted) && number("float", buoy, Fitted) &&
           open(room) && (crank == Fitted || buoy == Barge) &&
           (!won || (room == House && tide == 4 && buoy == Fitted)) && j == save();
  }

  string gauge() const {
    return "[" + string(tide, '=') + string(7 - tide, '.') + "]  Tide " + std::to_string(tide) + "/7";
  }

  string items(int where) const {
    if (crank == where) return "crank";
    if (crank == Fitted && buoy == where) return "float";
    return {};
  }

  string look() const {
    string text = string(rooms[room]) + "   " + gauge() + "\n";
    if (won) return text + "Gauge calibrated! The drum is tracing the tide. Play again with tidelock restart.";
    if (room == Deck) {
      text += "Two valves control the basin. Inlet adds 2 marks. Drain removes 3.\n";
      text += "  West   Sounding well   " + string(open(Well) ? "open" : "flooded (needs 0-1)") + "\n";
      text += "  East   Float barge     " + string(open(Barge) ? "open" : "grounded (needs 6-7)") + "\n";
      text += "  North  Gauge house     open";
    } else {
      if (room == Well) text += "A brass ring circles the lowest step.";
      if (room == Barge) text += crank == Fitted ? "The winch is raised. A ring glints on the mast." :
          "The winch holds a float underwater. A ring glints on the mast.";
      if (room == House) text += buoy == Fitted ? "The float sits in the gauge. A lever rests beside a plate." :
          "An empty gauge stands beside a lever and an engraved plate.";
      text += "\nBack to the valve deck with tidelock " + string(returns[room]) + ".";
    }
    if (auto item = items(room); !item.empty()) text += "\nHere you can take the " + item + ".";
    return text;
  }

  string hint() const {
    if (auto item = items(room); !item.empty()) return "Try tidelock take " + item + ".";
    const bool raised = crank == Fitted;
    int goal = raised ? buoy : crank;
    if (goal == Pocket) goal = raised ? House : Barge;
    if (goal == Fitted) goal = tide == 4 ? House : Deck;
    if (room != Deck && room != goal) return "Return to the valves with tidelock " + string(returns[room]) + ".";
    if (!open(goal) || goal == Deck) {
      const bool drain = goal == Well ? tide >= 3 : tide >= 6;
      return string("Adjust the tide with tidelock use ") + (drain ? "drain." : "inlet.");
    }
    if (room != goal) return "Try tidelock " + string(directions[goal]) + " to reach the " + rooms[goal] + ".";
    if (room == Barge) return "Raise the float with tidelock use crank.";
    if (buoy == Pocket) return "Fit the float with tidelock use float.";
    return "Start the recording drum with tidelock use lever.";
  }

  string inspect(const string& object) const {
    if (object == "ring" && room == Well) return "The bottom ring is stamped LOW 1.";
    if (object == "ring" && room == Barge) return "The mast ring is stamped HIGH 7.";
    if (object == "winch" && room == Barge)
      return crank == Fitted ? "The crank is latched in the winch." : "The winch needs a square crank.";
    if (room == House && (object == "plate" || object == "lever" || object == "gauge"))
      return "Fit the float. Set the tide halfway between the well and barge ring marks. Pull the lever.";
    if (room == Deck && (object == "inlet" || object == "drain"))
      return "The inlet adds 2. The drain removes 3. A valve sticks if it would pass 0 or 7.";
    if (object == "crank" && (crank == room || crank == Pocket)) return "A square crank marked WINCH.";
    if (object == "float" && (buoy == room || buoy == Pocket)) return "A copper float sized for the gauge.";
    return "You can't see that here. Try tidelock look.";
  }

  string use(const string& object) {
    if (room == Deck && (object == "inlet" || object == "drain")) {
      int next = tide + (object == "inlet" ? 2 : -3);
      if (next < 0 || next > 7) return "The valve sticks. The tide must stay between 0 and 7.";
      tide = next;
      return look();
    }
    if (room == Barge && (object == "crank" || object == "winch")) {
      if (crank == Fitted) return "The winch is already up.";
      if (crank != Pocket) return "The winch needs a crank. Try tidelock hint.";
      crank = Fitted;
      return "The crank clicks into place. The winch lifts a copper float out of the water.\nTry tidelock take float.";
    }
    if (room == House && (object == "float" || object == "gauge")) {
      if (buoy == Fitted) return "The float is already fitted.";
      if (buoy != Pocket) return "The gauge needs a float. Try tidelock hint.";
      buoy = Fitted;
      return "The float slides into the gauge. Try tidelock inspect plate.";
    }
    if (room == House && object == "lever") {
      if (buoy != Fitted) return "The gauge needs a float.";
      if (tide != 4) return "The pen misses the center line. Check the plate and both ring marks.";
      won = true;
      return "    _     _     _\n___/ \\___/ \\___/ \\___\nGauge calibrated! The first tide trace rolls off the drum.\n"
             "You win! Play again with tidelock restart.";
    }
    return "That won't work here. Try tidelock look or tidelock hint.";
  }

  string turn(const string& verb, const string& object) {
    if (verb == "restart" && object.empty()) {
      *this = {};
      return look();
    }
    if (verb == "look" && object.empty()) return look();
    if (verb == "hint" && object.empty()) return hint();
    if (verb == "inventory" && object.empty()) {
      auto item = items(Pocket);
      return item.empty() ? "Your pockets are empty." : "You carry the " + item + ".";
    }
    if (!object.empty()) {
      if (verb == "use") return use(object);
      if (verb == "inspect" || verb == "look") return inspect(object);
      if (verb == "take" || verb == "drop") {
        const bool take = verb == "take";
        if (items(take ? room : Pocket) != object)
          return take ? "You can't take that here. Try tidelock look." : "You aren't carrying that.";
        (object == "crank" ? crank : buoy) = take ? Pocket : room;
        return (take ? "Picked up the " : "Dropped the ") + object + ".";
      }
      if (verb != "go") return {};
    }
    const auto& dir = object.empty() ? verb : object;
    for (string_view compass : {"north", "east", "south", "west"}) {
      if (dir != compass && dir != compass.substr(0, 1)) continue;
      if (room != Deck && compass == returns[room]) {
        room = Deck;
        return look();
      }
      for (int next = Well; room == Deck && next <= House; ++next) {
        if (compass != directions[next]) continue;
        if (!open(next)) return next == Well ? "The well is flooded. Lower the tide to 0 or 1." :
                                                "The barge is grounded. Raise the tide to 6 or 7.";
        room = next;
        return look();
      }
      return "No route that way. Try tidelock look.";
    }
    return {};
  }
};
}  // namespace

TerminalReply tidelock(const std::vector<string>& args, VFS& fs, const string&) {
  auto invalid = [] { return TerminalReply::error("tidelock: unknown action. Try tidelock help.", 2); };
  if (args.empty() || args.size() > 3) return invalid();
  const string verb = args.size() > 1 ? args[1] : "look";
  if (args.size() == 2 && (verb == "help" || verb == "--help" || verb == "-h")) return {{help}};
  if (verb.empty() || (args.size() == 3 && args[2].empty())) return invalid();

  Game game;
  const auto id = fs.resolve(save_path);
  if (id.err != Err::NotFound && (!is_ok(id.err) || !game.load(fs.get_node(id.value))))
    return TerminalReply::error("tidelock: cannot load " + string(save_path) +
                                ". Move it aside to start a new game.");
  const auto before = game.save();
  const bool finished = game.won;
  auto text = game.turn(verb, args.size() > 2 ? args[2] : "");
  if (text.empty()) return invalid();
  if (finished && verb != "restart" && verb != "look")
    return {{"The gauge is calibrated. Start again with tidelock restart.\n"}};
  if (args.size() == 1)
    text = "TIDELOCK    Restore the station's sea gauge.\n" + text +
           "\nTry tidelock look, tidelock help or tidelock hint.";
  auto after = game.save();
  if (after != before) {
    const auto data = after.dump();
    const auto result = fs.write(save_path, ByteVec(data.begin(), data.end()),
                                 is_ok(id.err) ? Create::Must : Create::Never, false);
    if (!is_ok(result.err)) return TerminalReply::error("tidelock: cannot save the move. " + result.msg);
  }
  return {{text + "\n"}};
}
