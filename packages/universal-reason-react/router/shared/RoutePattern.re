/* Pure segment matching shared with the standalone Worker bundle. */
let matchPattern = (patternSegments, pathSegments) => {
  let rec loop = (patternSegments, pathSegments, params) =>
    switch (patternSegments, pathSegments) {
    | ([], remainingSegments) => Some((remainingSegments, List.rev(params)))
    | ([patternSegment, ...remainingPattern], [pathSegment, ...remainingPath]) =>
      if (String.starts_with(patternSegment, ~prefix=":")) {
        let key =
          patternSegment->String.sub(1, String.length(patternSegment) - 1);
        loop(remainingPattern, remainingPath, [(key, pathSegment), ...params]);
      } else if (patternSegment == pathSegment) {
        loop(remainingPattern, remainingPath, params);
      } else {
        None;
      }
    | _ => None
    };

  loop(patternSegments, pathSegments, []);
};
