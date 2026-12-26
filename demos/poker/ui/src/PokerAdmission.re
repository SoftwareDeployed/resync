/* A binding may supply one admission to its transport. Clear the
   capability before invoking user code, including on reentrant reads. */
let once = value => {
  let slot = ref(Some(value));
  let clear = () => slot := None;
  let take = () => {
    let current = slot^;
    clear();
    current;
  };
  (take, clear);
};
