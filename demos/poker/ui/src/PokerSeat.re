open PokerTypes;

let initials = name => {
  let prefix = "Player ";
  let start = String.length(prefix);
  let length = String.length(name);
  length > start && String.sub(name, 0, start) == prefix
    ? String.sub(name, start, length - start)
    : String.sub(name, 0, min(1, length));
};

[@react.component]
let make = (~game: game, ~index: int, ~sittingOut: bool, ~faceUp: bool, ~equity: option(string)) => {
  let player = game.players[index];
  let active = game.currentPlayer == Some(index);
  let reveal = faceUp && (index == PokerEngine.humanIndex || PokerEngine.isContender(player));
  let hasCards = Array.length(player.holeCards) > 0;
  let classes =
    "seat seat-"
    ++ string_of_int(index)
    ++ (active ? " seat-active" : "")
    ++ (sittingOut ? " seat-away" : "")
    ++ (player.folded ? " seat-folded" : "")
    ++ (player.busted ? " seat-busted" : "");
  let label =
    player.name
    ++ ", "
    ++ string_of_int(player.chips)
    ++ " chips"
    ++ (game.handNumber > 0 && game.dealer == index && !player.busted ? ", dealer" : "")
    ++ (game.handNumber > 0 && game.smallBlind == index && !player.busted ? ", small blind" : "")
    ++ (game.handNumber > 0 && game.bigBlind == index && !player.busted ? ", big blind" : "")
    ++ (active ? ", active turn" : "")
    ++ (sittingOut ? ", sitting out" : "")
    ++ (player.busted ? ", busted" : "");

  /* Keep all six anchors in the DOM so the dealing animation can skip
     empty seats without changing the button's clockwise index. */
  player.name == "" ? <div className=classes ariaHidden={true} /> :
  <div className=classes role="group" ariaLabel=label>
    <div className="avatar" ariaHidden={true}>
      <span> {React.string(initials(player.name))} </span>
    </div>
    {game.handNumber > 0 && game.dealer == index && !player.busted
       ? <span className="dealer-button" title="Dealer" ariaLabel="Dealer"> {React.string("D")} </span>
       : React.null}
    {game.handNumber > 0 && game.smallBlind == index && !player.busted
       ? <span className="blind-badge"> {React.string("SB")} </span>
       : React.null}
    {game.handNumber > 0 && game.bigBlind == index && !player.busted
       ? <span className="blind-badge blind-badge-bb"> {React.string("BB")} </span>
       : React.null}
    <div className="seat-cards" ariaHidden={player.folded}>
      {hasCards
         ? Array.init(Array.length(player.holeCards), cardIndex =>
             <PokerCard
               key={string_of_int(game.handNumber) ++ "-" ++ string_of_int(cardIndex)}
               card={Some(player.holeCards[cardIndex])}
               hidden={!reveal}
               compact=true
             />
           )
           ->React.array
         : React.null}
    </div>
    <div className="seat-panel">
      <strong> {React.string(player.name)} </strong>
      {switch (equity) {
       | Some(value) =>
         <span className="stack live-equity" ariaLabel={player.name ++ " showdown equity: " ++ value}>
           {React.string(value)}
         </span>
       | None =>
         <span className="stack">
           {React.string(sittingOut ? "Sitting out" : string_of_int(player.chips) ++ " chips")}
         </span>
       }}
      {sittingOut || player.lastAction == ""
         ? React.null
         : <span
               className="last-action"
               key={string_of_int(game.handNumber) ++ PokerEngine.streetName(game.street) ++ player.lastAction}>
               {React.string(player.lastAction)}
             </span>}
    </div>
    {player.streetCommitted > 0 && !game.handOver
       ? <PokerChipStack amount=player.streetCommitted />
       : React.null}
  </div>;
};
