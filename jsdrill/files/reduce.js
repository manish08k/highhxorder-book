function reduce(elements, cb, startingValue) {
  let result = startingValue;
  let startIndex = 0;

  if (startingValue === undefined) {
    result = elements[0];
    startIndex = 1;
  }

  for (let i = startIndex; i < elements.length; i++) {
    result = cb(result, elements[i]);
  }

  return result;
}

module.exports = reduce;
