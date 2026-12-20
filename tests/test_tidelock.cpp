#include "core/json.hpp"
#include "fs/vfs.hpp"
#include "kernel/tidelock.hpp"

#include <cassert>
#include <iostream>
#include <sstream>

int main() {
  VFS fs;
  const std::string save = "/home/user/.tidelock.json";
  assert(is_ok(fs.mkdir("/home/user", true).err));
  auto play = [&](const std::string& line, int expected = 0) {
    std::vector<std::string> args{"tidelock"};
    std::istringstream input(line);
    for (std::string word; input >> word;) args.push_back(word);
    auto reply = tidelock(args, fs, "/");
    assert(reply.code == expected);
    const auto& stream = expected ? reply.errors : reply.output;
    assert(stream.size() == 1);
    return stream.front();
  };
  auto expect = [&](const std::string& line, const std::string& text, int expected = 0) {
    auto output = play(line, expected);
    if (output.find(text) == std::string::npos) {
      std::cerr << "tidelock " << line << " expected " << text << " but got " << output << '\n';
      std::abort();
    }
  };

  const auto start = fs.epoch();
  for (auto flag : {"--help", "-h", "help"}) assert(play(flag).starts_with("Usage: tidelock"));
  expect("", "TIDELOCK");
  expect("look", "Tide 3/7");
  expect("inventory", "empty");
  expect("west", "flooded");
  expect("east", "grounded");
  expect("take float", "can't take");
  for (auto invalid : {"dance", "go", "inspect", "take", "use", "restart now", "go north twice"})
    expect(invalid, "tidelock help", 2);
  assert(fs.epoch() == start && !fs.exists(save));

  expect("go north", "Gauge house");
  expect("inspect plate", "halfway");
  expect("use lever", "needs a float");
  expect("south", "Valve deck");
  expect("hint", "use drain");
  expect("use drain", "Tide 0/7");
  expect("use drain", "sticks");
  expect("w", "Sounding well");
  expect("inspect ring", "LOW 1");
  expect("take crank", "Picked up");
  expect("inventory", "crank");
  expect("east", "Valve deck");
  expect("drop crank", "Dropped");
  expect("inventory", "empty");
  expect("hint", "take crank");
  expect("take crank", "Picked up");
  for (int i = 0; i < 3; ++i) play("use inlet");
  expect("use inlet", "sticks");
  expect("e", "Float barge");
  expect("inspect ring", "HIGH 7");
  expect("take float", "can't take");
  expect("use crank", "lifts");
  expect("take float", "Picked up");
  expect("inventory", "float");
  expect("west", "Valve deck");
  expect("n", "Gauge house");
  expect("use float", "slides");
  expect("use lever", "misses");
  expect("s", "Valve deck");
  for (auto valve : {"drain", "inlet", "inlet", "drain"}) play(std::string("use ") + valve);
  expect("look", "Tide 4/7");
  expect("north", "Gauge house");
  expect("use lever", "You win!");
  const auto finished = fs.epoch();
  expect("dance", "tidelock help", 2);
  expect("south", "tidelock restart");
  expect("look", "calibrated");
  assert(fs.epoch() == finished);
  expect("restart", "Tide 3/7");
  expect("inventory", "empty");

  // Neither a move nor restart can replace unrelated data or invalid saves.
  auto state = json::parse(fs.read_text(save).value);
  auto reject = [&](const std::string& data) {
    assert(is_ok(fs.write(save, ByteVec(data.begin(), data.end()), Create::Must, false).err));
    const auto epoch = fs.epoch();
    expect("restart", "Move it aside", 1);
    expect("use drain", "Move it aside", 1);
    expect("-h", "Usage: tidelock");
    assert(epoch == fs.epoch() && fs.read_text(save).value == data);
  };
  reject("a private note");
  reject(std::string(512, 'x'));
  for (auto key : {"room", "tide", "crank", "float"}) {
    auto invalid = state;
    invalid[key] = UINT64_MAX;
    reject(invalid.dump());
  }
  state["won"] = true;
  reject(state.dump());
  assert(is_ok(fs.remove(save, false).err) && is_ok(fs.mkdir(save, false).err));
  expect("restart", "Move it aside", 1);
  std::cout << "test_tidelock: PASS\n";
}
